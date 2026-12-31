#pragma once

#include "application_state.hh"
#include "base_thread.hh"
#include "filesystem.hh"
#include "https_client.hh"
#include "messages.hh"
#include "post_office.hh"
#include "traccar_uploader_state_machine_base.hh"

#include <optional>
#include <string>
#include <string_view>

struct TraccarUploaderStateData : TraccarUploaderStateMachineData
{
    struct Uploading : TraccarUploaderStateMachineData::Uploading
    {
        bool all_uploaded {false};
    };

    struct UploadFailed : TraccarUploaderStateMachineData::UploadFailed
    {
        os::TimerHandle timer;
    };
};

/**
 * @brief Uploads compacted trips to a Traccar server, with the OsmAnd protocol
 *
 * When the disk is mounted, traccar.txt is imported into the configuration (and thereby the
 * NVM), if it has changed since the last import. It's JSON, with the server url, the device id for real trips,
 * and optionally the device id for demo trips:
 *
 *   {"url": "https://host.tailnet.ts.net", "id": "k3v9x2qmw7rt", "demo_id": "p8d4n6hzc1ya"}
 *
 * While wifi is connected, every line of the trips in <root>/log is sent as one request. A
 * completely uploaded trip is moved to <root>/sent. Nothing is uploaded without an id, and demo
 * trips not without a demo id.
 *
 * The points are sent with the ignition on, except for the last one of a trip. With
 * report.trip.useIgnition set in Traccar, it gets the same trips instead of guessing them.
 *
 * An interrupted upload continues after the last sent point, whose UTC is kept in the NVM. After
 * a power-off, some points are sent again (see kProgressInterval) and stored twice, since Traccar
 * only filters duplicates of the newest point.
 *
 * AS::traccar::upload_active is set while points are sent, but not while waiting to retry.
 */
class TraccarUploader
    : public os::BaseThread,
      public TraccarUploaderStateMachineBase<TraccarUploader, TraccarUploaderStateData>
{
public:
    static constexpr auto kConfigurationFile = "traccar.txt";
    static constexpr auto kSentDirectory = "sent";
    /// Time until a failed upload is retried, while wifi is connected
    static constexpr auto kRetryTime = milliseconds(5min);
    /// The number of sent points between progress updates (NVM writes)
    static constexpr auto kProgressInterval = 50u;

    struct PointRequest
    {
        uint32_t utc;
        std::string url;
    };

    TraccarUploader(ApplicationState& state,
                    PostOffice<MSG::AllMessages>& post_office,
                    Filesystem& filesystem,
                    HttpsClient& https_client);

    /// The OsmAnd request for a trip line, without the ignition, or nothing if the line is broken
    static std::optional<PointRequest>
    CreatePointRequest(std::string_view server, std::string_view device_id, std::string_view line);

private:
    friend TraccarUploaderStateMachineBase;

    // TraccarUploaderStateMachineBase, see traccar_uploader_state_machine.md
    WaitForDisk::Next Evaluate(WaitForDisk&);
    ImportConfiguration::Next Evaluate(ImportConfiguration&);
    WaitForWifi::Next Evaluate(WaitForWifi&);
    Uploading::Next Evaluate(Uploading& state);
    Idle::Next Evaluate(Idle&);
    UploadFailed::Next Evaluate(UploadFailed& state);

    void Enter(ImportConfiguration&);
    void Enter(Uploading& state);
    void Enter(UploadFailed& state);

    void OnTransition(State from, State to);

    std::optional<milliseconds> OnActivation() final;

    void ReadConfigurationFile();

    /// Upload every pending trip, true if there's nothing left
    bool UploadAll();

    /// Upload a trip from <root>/log, true if it's completely uploaded
    bool Upload(std::string_view root, std::string_view device_id, std::string_view name);

    ApplicationState& m_state;
    Filesystem& m_filesystem;
    HttpsClient& m_https_client;
    ListenerCookie m_listener;
    std::unique_ptr<Mailbox<MSG::AllMessages>> m_mailbox;

    /// Compacted since the last upload was started
    bool m_new_trip {false};
};
