#include "traccar_uploader.hh"

#include "fnv1a_hash.hh"
#include "json_object.hh"
#include "split_string.hh"
#include "trip_compactor.hh"
#include "trip_recorder.hh"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fmt/format.h>
#include <iterator>
#include <span>

namespace
{

constexpr auto kKmhPerKnot = 1.852f;

constexpr auto kIgnitionOn = "&ignition=true";
constexpr auto kIgnitionOff = "&ignition=false";

// Unreserved characters as they are, everything else percent-encoded
std::string
UrlEncode(std::string_view value)
{
    std::string out;
    for (auto ch : value)
    {
        if (std::isalnum(static_cast<unsigned char>(ch)) ||
            std::string_view("-._~").find(ch) != std::string_view::npos)
        {
            out += ch;
        }
        else
        {
            out += fmt::format("%{:02X}", static_cast<uint8_t>(ch));
        }
    }

    return out;
}

// The UTC of a trip line, or nothing if the line is broken
std::optional<uint32_t>
GetUtc(const std::optional<JsonObject>& json)
{
    return json ? json->Get<uint32_t>("utc") : std::nullopt;
}

// The lines after the one with the UTC, or all of them if it isn't in the trip
std::span<const std::string_view>
LinesAfter(std::span<const std::string_view> lines, uint32_t last_sent_utc)
{
    const auto it = std::ranges::find_if(lines, [last_sent_utc](auto line) {
        return GetUtc(JsonObject::Parse(line)) == last_sent_utc;
    });

    return it == lines.end() ? lines : std::span(std::next(it), lines.end());
}

std::string
PathIn(std::string_view root, std::string_view directory, std::string_view name)
{
    return fmt::format("{}/{}", TripRecorder::Directory(root, directory), name);
}

} // namespace

TraccarUploader::TraccarUploader(ApplicationState& state,
                                 PostOffice<MSG::AllMessages>& post_office,
                                 Filesystem& filesystem,
                                 HttpsClient& https_client)
    : m_state(state)
    , m_filesystem(filesystem)
    , m_https_client(https_client)
    , m_listener(
          m_state.AttachListener<AS::wifi::connected, AS::disk_volume::mounted>(GetNotifier()))
    , m_mailbox(post_office.Subscribe<MSG::new_compacted_trip>(GetNotifier()))
{
}

std::optional<milliseconds>
TraccarUploader::OnActivation()
{
    m_mailbox->Collect().On<MSG::new_compacted_trip>([this](auto) { m_new_trip = true; });

    RunStateMachine();

    return std::nullopt;
}

void
TraccarUploader::ReadConfigurationFile()
{
    auto data = m_filesystem.ReadFile(kConfigurationFile);
    if (!data)
    {
        // Keep the configuration from the NVM
        return;
    }

    // Only import a changed file, like ssid.txt
    const auto hash = Fnv1aHash(*data);
    if (hash == m_state.Get<AS::traccar::configuration_file_hash>())
    {
        return;
    }

    auto json = JsonObject::Parse(*data);
    if (!json)
    {
        printf("TraccarUploader: %s isn't a JSON object, ignoring it\n", kConfigurationFile);
        return;
    }

    auto server = json->Get<std::string>("url").value_or("");
    // Without the trailing slash, which is added for each request
    while (server.ends_with('/'))
    {
        server.pop_back();
    }

    auto qw = m_state.CheckoutQueuedWriter<AS::traccar>();

    qw.Set<AS::traccar::configuration>({
        .url = server,
        .id = json->Get<std::string>("id").value_or(""),
        .demo_id = json->Get<std::string>("demo_id").value_or(""),
    });
    qw.Set<AS::traccar::configuration_file_hash>(hash);
    // A new server (or device) needs a partly uploaded trip from the start
    qw.Set<AS::traccar::last_sent_utc>(0);

    printf("TraccarUploader: imported %s\n", kConfigurationFile);
}

bool
TraccarUploader::UploadAll()
{
    const auto traccar = m_state.Get<AS::traccar::configuration>();
    if (traccar->url.empty())
    {
        return true;
    }

    for (const auto& [root, device_id] : {std::pair {TripRecorder::kTripsRoot, traccar->id},
                                          std::pair {TripRecorder::kDemoRoot, traccar->demo_id}})
    {
        if (device_id.empty())
        {
            continue;
        }

        for (const auto& entry : m_filesystem.ListDirectory(
                 TripRecorder::Directory(root, TripCompactor::kLogDirectory)))
        {
            // Stop at the first failure, since the server is probably unreachable
            if (!entry.is_directory && !Upload(root, device_id, entry.name))
            {
                return false;
            }
        }
    }

    return true;
}

bool
TraccarUploader::Upload(std::string_view root, std::string_view device_id, std::string_view name)
{
    const auto log_path = PathIn(root, TripCompactor::kLogDirectory, name);

    auto data = m_filesystem.ReadFile(log_path);
    if (!data)
    {
        // Removed since it was listed
        return true;
    }

    // Read at once, since compacted trips have a bounded size
    const auto lines =
        SplitLines(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()));
    auto unsent = LinesAfter(lines, m_state.Get<AS::traccar::last_sent_utc>());

    const auto server = m_state.Get<AS::traccar::configuration>()->url;

    // Without broken lines at the end, so that the last line is the end of the trip
    while (!unsent.empty() && !CreatePointRequest(server, device_id, unsent.back()))
    {
        unsent = unsent.first(unsent.size() - 1);
    }

    std::optional<uint32_t> last_sent_utc;
    auto sent = 0u;
    for (const auto& line : unsent)
    {
        auto request = CreatePointRequest(server, device_id, line);
        if (!request)
        {
            // Skip broken lines
            continue;
        }

        const auto end_of_trip = &line == &unsent.back();
        m_state.Set<AS::traccar::upload_active>(true);
        if (!m_https_client.Get(request->url + (end_of_trip ? kIgnitionOff : kIgnitionOn)))
        {
            // Continue with this point next time. If it did arrive after all, it's the newest
            // point, which Traccar filters
            if (last_sent_utc)
            {
                m_state.Set<AS::traccar::last_sent_utc>(*last_sent_utc);
            }
            return false;
        }

        last_sent_utc = request->utc;
        sent++;
        if (sent % kProgressInterval == 0)
        {
            m_state.Set<AS::traccar::last_sent_utc>(*last_sent_utc);
        }
    }
    // Nothing is sent again if the trip can't be moved
    if (last_sent_utc)
    {
        m_state.Set<AS::traccar::last_sent_utc>(*last_sent_utc);
    }

    // Done, so that only pending trips are left in the log directory. A trip with the same name
    // is replaced, e.g., if it was copied back to be uploaded again
    const auto sent_path = PathIn(root, kSentDirectory, name);
    if (m_filesystem.FileExists(sent_path))
    {
        m_filesystem.Remove(sent_path);
    }
    if (!m_filesystem.Move(log_path, sent_path))
    {
        // Tried again on the next upload
        printf("TraccarUploader: can't move %s to %s\n", log_path.c_str(), sent_path.c_str());
        return true;
    }

    // So that the trip is sent from the start, if it's moved back
    m_state.Set<AS::traccar::last_sent_utc>(0);

    return true;
}

std::optional<TraccarUploader::PointRequest>
TraccarUploader::CreatePointRequest(std::string_view server,
                                    std::string_view device_id,
                                    std::string_view line)
{
    auto json = JsonObject::Parse(line);
    auto utc = GetUtc(json);
    if (!utc)
    {
        return std::nullopt;
    }

    auto latitude = json->Get<double>("lat");
    auto longitude = json->Get<double>("lon");
    if (!latitude || !longitude)
    {
        return std::nullopt;
    }

    auto out = fmt::format("{}/?id={}&timestamp={}&lat={:.6f}&lon={:.6f}",
                           server,
                           UrlEncode(device_id),
                           *utc,
                           *latitude,
                           *longitude);

    // Recorded in km/h. Traccar reads OsmAnd speeds in knots
    if (auto speed = json->Get<float>("speed"))
    {
        out += fmt::format("&speed={:.1f}", *speed / kKmhPerKnot);
    }
    if (auto soc = json->Get<int64_t>("soc"))
    {
        out += fmt::format("&batt={}", *soc);
    }
    // Not part of the protocol, so stored as an attribute by Traccar. Not as "power", which is the
    // supply voltage there
    if (auto power = json->Get<int64_t>("power"))
    {
        out += fmt::format("&watts={}", *power);
    }

    return PointRequest {*utc, std::move(out)};
}


void
TraccarUploader::OnTransition(State from, State to)
{
    printf("TraccarUploader: %s -> %s\n", StateName(from).data(), StateName(to).data());
}


// WaitForDisk
TraccarUploader::WaitForDisk::Next
TraccarUploader::Evaluate(WaitForDisk&)
{
    if (m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kImportConfiguration;
    }

    return kStay;
}


// ImportConfiguration
void
TraccarUploader::Enter(ImportConfiguration&)
{
    ReadConfigurationFile();
}

TraccarUploader::ImportConfiguration::Next
TraccarUploader::Evaluate(ImportConfiguration&)
{
    return State::kWaitForWifi;
}


// WaitForWifi
TraccarUploader::WaitForWifi::Next
TraccarUploader::Evaluate(WaitForWifi&)
{
    if (!m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kWaitForDisk;
    }
    if (m_state.Get<AS::wifi::connected>())
    {
        return State::kUploading;
    }

    return kStay;
}


// Uploading
void
TraccarUploader::Enter(Uploading& state)
{
    // Trips compacted from now on might be missed below
    m_new_trip = false;

    state.all_uploaded = UploadAll();
    m_state.Set<AS::traccar::upload_active>(false);
}

TraccarUploader::Uploading::Next
TraccarUploader::Evaluate(Uploading& state)
{
    if (state.all_uploaded)
    {
        return State::kIdle;
    }

    return State::kUploadFailed;
}


// Idle
TraccarUploader::Idle::Next
TraccarUploader::Evaluate(Idle&)
{
    if (!m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kWaitForDisk;
    }
    if (!m_state.Get<AS::wifi::connected>())
    {
        return State::kWaitForWifi;
    }
    if (m_new_trip)
    {
        return State::kUploading;
    }

    return kStay;
}


// UploadFailed
void
TraccarUploader::Enter(UploadFailed& state)
{
    state.timer = StartTimer(kRetryTime);
}

TraccarUploader::UploadFailed::Next
TraccarUploader::Evaluate(UploadFailed& state)
{
    if (!m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kWaitForDisk;
    }
    if (!m_state.Get<AS::wifi::connected>())
    {
        return State::kWaitForWifi;
    }
    if (m_new_trip || state.timer->IsExpired())
    {
        return State::kUploading;
    }

    return kStay;
}
