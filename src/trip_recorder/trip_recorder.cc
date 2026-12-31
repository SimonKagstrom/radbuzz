#include "trip_recorder.hh"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>

// No std::format here: with floats, it links ~150 KB of float formatting and locale code

namespace
{

// More than a line, so that a full buffer doesn't need to grow
constexpr auto kMaxLineSize = 256uz;

constexpr auto kPowersOfTen = std::array<int64_t, 7> {1, 10, 100, 1000, 10000, 100000, 1000000};

void
AppendInteger(std::string& out, std::integral auto value, int base = 10, int width = 0)
{
    std::array<char, 24> buf;
    auto [end, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value, base);

    out.append(std::max(0, width - static_cast<int>(end - buf.data())), '0');
    out.append(buf.data(), end);
}

// Like std::format("{:.Nf}"), or null (which is valid JSON, unlike nan) if not finite
void
AppendFixed(std::string& out, double value, int decimals)
{
    if (!std::isfinite(value))
    {
        out += "null";
        return;
    }

    const auto scale = kPowersOfTen[decimals];
    auto scaled = std::llround(value * scale);
    if (scaled < 0)
    {
        out += '-';
        scaled = -scaled;
    }

    AppendInteger(out, scaled / scale);
    out += '.';
    AppendInteger(out, scaled % scale, 10, decimals);
}

} // namespace

TripRecorder::TripRecorder(ApplicationState& state,
                           PostOffice<MSG::AllMessages>& post_office,
                           Filesystem& filesystem)
    : m_state(state)
    , m_filesystem(filesystem)
    , m_listener(
          m_state.AttachListener<AS::pixel_position, AS::is_moving, AS::disk_volume::mounted>(
              GetNotifier()))
    , m_state_cache(m_state)
    , m_post_office(post_office)
    , m_mailbox(m_post_office.Subscribe<MSG::reset_trip>(GetNotifier()))
{
    m_buffer.reserve(kBufferSize + kMaxLineSize);
}

std::string
TripRecorder::Directory(std::string_view root, std::string_view directory)
{
    return std::string(root) + "/" + std::string(directory);
}

void
TripRecorder::CloseOldTrips()
{
    // A trip left from before a power-off is closed, the same as on a reset
    const auto current = Directory(kTripsRoot, kCurrentDirectory);
    const auto raw = Directory(kTripsRoot, kRawDirectory);
    for (const auto& entry : m_filesystem.ListDirectory(current))
    {
        if (entry.is_directory || IsCurrentTrip(kTripsRoot, entry.name))
        {
            continue;
        }

        if (m_filesystem.Move(Directory(current, entry.name), Directory(raw, entry.name)))
        {
            m_post_office.Send<MSG::new_recorded_trip>();
        }
        else
        {
            printf("TripRecorder: can't move %s to %s\n", entry.name.c_str(), raw.c_str());
        }
    }

    // A demo trip is only kept on a reset, so that it's a deliberate choice
    const auto demo_current = Directory(kDemoRoot, kCurrentDirectory);
    for (const auto& entry : m_filesystem.ListDirectory(demo_current))
    {
        if (!entry.is_directory && !IsCurrentTrip(kDemoRoot, entry.name) &&
            !m_filesystem.Remove(Directory(demo_current, entry.name)))
        {
            printf("TripRecorder: can't remove demo trip %s\n", entry.name.c_str());
        }
    }
}

bool
TripRecorder::IsCurrentTrip(std::string_view root, std::string_view name) const
{
    return root == m_root && name == m_filename;
}

std::optional<milliseconds>
TripRecorder::OnActivation()
{
    m_mailbox->Collect().On<MSG::reset_trip>([this](auto reset) {
        if (!m_filename.empty() && !reset->keep_recorded_trip)
        {
            // Not on file if the buffer was never full. A demo trip is otherwise removed at the
            // next startup if this fails
            m_buffer.clear();
            m_filesystem.Remove(PathIn(kCurrentDirectory));

            m_filename.clear();
        }
        if (!m_filename.empty())
        {
            Flush();
            if (!m_filesystem.Move(PathIn(kCurrentDirectory), PathIn(kRawDirectory)))
            {
                // Left in current, so the next trip still starts in a new file
                printf("TripRecorder: can't move %s to %s\n",
                       m_filename.c_str(),
                       Directory(m_root, kRawDirectory).c_str());
            }
            else
            {
                m_post_office.Send<MSG::new_recorded_trip>();
            }

            m_filename.clear();
        }
    });

    RunStateMachine();

    return std::nullopt;
}

void
TripRecorder::HandlePendingData()
{
    // The pixel position is less noisy than the GPS position, and changes only when moving at
    // least a few meters. Written together with the position and time by the GPS reader
    m_state_cache.Pull()
        .OnChanged<AS::pixel_position>([this]() { Record(*m_state.Get<AS::gps::position>()); })
        .OnNewValue<AS::is_moving>([this](auto is_moving) {
            if (!is_moving)
            {
                Flush();
            }
        });
}

void
TripRecorder::Record(const GpsData& data)
{
    if (!m_state.Get<AS::is_moving>())
    {
        return;
    }

    auto utc = m_state.Get<AS::gps::utc>();
    if (utc == 0 || utc == m_last_utc)
    {
        return;
    }
    m_last_utc = utc;

    if (m_filename.empty())
    {
        // Demo mode changes send a trip reset, so the whole trip is in the same mode
        m_root = m_state.Get<AS::demo_mode>() ? kDemoRoot : kTripsRoot;
        m_filename.clear();
        AppendInteger(m_filename, utc, 16, 8);
        m_filename += ".jsl";
    }

    // E.g., {"utc":1774269319,"lat":59.329300,"lon":18.068600,"speed":30.0,"power":-1234,"soc":76}
    m_buffer += R"({"utc":)";
    AppendInteger(m_buffer, utc);
    m_buffer += R"(,"lat":)";
    AppendFixed(m_buffer, data.position.latitude, 6);
    m_buffer += R"(,"lon":)";
    AppendFixed(m_buffer, data.position.longitude, 6);
    m_buffer += R"(,"speed":)";
    AppendFixed(m_buffer, data.speed, 1);
    m_buffer += R"(,"power":)";
    AppendInteger(m_buffer, m_state.Get<AS::current_power_w>());
    m_buffer += R"(,"soc":)";
    AppendInteger(m_buffer, m_state.Get<AS::battery::soc>());
    m_buffer += "}\n";

    if (m_buffer.size() >= kBufferSize)
    {
        Flush();
    }
}

void
TripRecorder::Flush()
{
    if (m_buffer.empty())
    {
        return;
    }

    auto file = m_filesystem.OpenWritable(PathIn(kCurrentDirectory));
    if (!file || !file->Write(std::as_bytes(std::span(m_buffer))) || !file->Sync())
    {
        // Dropped, so that the buffer doesn't grow without bounds
        printf("TripRecorder: can't write %s, dropping %zu bytes\n",
               m_filename.c_str(),
               m_buffer.size());
    }

    m_buffer.clear();
}

std::string
TripRecorder::PathIn(std::string_view directory) const
{
    return Directory(Directory(m_root, directory), m_filename);
}


void
TripRecorder::OnTransition(State from, State to)
{
    printf("TripRecorder: %s -> %s\n", StateName(from).data(), StateName(to).data());
}


// WaitForDisk
TripRecorder::WaitForDisk::Next
TripRecorder::Evaluate(WaitForDisk&)
{
    if (m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kRecording;
    }

    return kStay;
}


// Recording
void
TripRecorder::Enter(Recording&)
{
    CloseOldTrips();

    // From before the disk was unmounted, if any
    Flush();
}

TripRecorder::Recording::Next
TripRecorder::Evaluate(Recording&)
{
    if (!m_state.Get<AS::disk_volume::mounted>())
    {
        return State::kWaitForDisk;
    }

    HandlePendingData();

    return kStay;
}
