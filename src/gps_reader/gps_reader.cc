#include "gps_reader.hh"

#include "wgs84_to_osm_point.hh"

#include <cassert>
#include <etl/queue_spsc_atomic.h>
#include <span>


GpsReader::GpsReader(ApplicationState& application_state, hal::IGps& gps)
    : m_application_state(application_state)
    , m_gps(gps)
{
    // Probably where the first fix will be, so that the right map is loaded in advance
    auto home = HomePositionOrDefault(*m_application_state.Get<AS::configuration::home_position>());

    if (auto pixel_position = Wgs84ToOsmPoint(home, kDefaultZoom); pixel_position)
    {
        m_application_state.Set<AS::pixel_position>(*pixel_position);
    }
}

std::optional<milliseconds>
GpsReader::OnActivation()
{
    auto data = m_gps.WaitForData(GetNotifier());

    if (!data)
    {
        // No data, wait for the next activation
        return std::nullopt;
    }

    if (data->position)
    {
        m_position = data->position;
    }
    if (data->speed)
    {
        m_speed = data->speed;
    }
    if (data->heading)
    {
        m_heading = data->heading;
    }

    auto qw = m_application_state.CheckoutQueuedWriter<AS::gps::position,
                                                       AS::pixel_position,
                                                       AS::gps::status,
                                                       AS::gps::utc>();


    if (m_application_state.Get<AS::demo_mode>())
    {
        // No resetting of the state done while in demo mode. The time is also set by the demo
        // app, which runs it faster
        m_gps_timeout_timer = nullptr;
        m_gps_data_timeout_timer = nullptr;

        return std::nullopt;
    }

    if (data->utc)
    {
        qw.Set<AS::gps::utc>(*data->utc);
    }

    if (m_application_state.Get<AS::gps::status>() == GpsStatus::kSilent)
    {
        // We have data, so at least NoFix should be set
        qw.Set<AS::gps::status>(GpsStatus::kNoFix);
    }

    // Restart on every reception, so that it only expires when data dries up
    m_gps_data_timeout_timer = StartTimer(5s, [this]() {
        if (m_application_state.Get<AS::demo_mode>() == false)
        {
            m_application_state.Set<AS::gps::status>(GpsStatus::kSilent);
        }
        return std::nullopt;
    });

    if (!m_position || !m_speed || !m_heading)
    {
        // Wait for the complete data
        return std::nullopt;
    }

    GpsData mangled;

    mangled.position = *m_position;
    mangled.heading = *m_heading;
    mangled.speed = *m_speed * 1.852f; // Convert from knots to km/h

    // Disable, and restart again
    qw.Set<AS::gps::position>(mangled);
    if (auto pixel_pos = Wgs84ToOsmPoint(mangled.position, kDefaultZoom); pixel_pos)
    {
        qw.Set<AS::pixel_position>(*pixel_pos);
    }
    qw.Set<AS::gps::status>(GpsStatus::kPositionValid);

    m_gps_timeout_timer = StartTimer(10s, [this]() {
        // Only downgrade a valid position, i.e., don't override kSilent if data has dried up
        if (m_application_state.Get<AS::gps::status>() == GpsStatus::kPositionValid)
        {
            m_application_state.Set<AS::gps::status>(GpsStatus::kNoFix);
        }
        return std::nullopt;
    });
    Reset();

    return std::nullopt;
}


void
GpsReader::Reset()
{
    m_position = std::nullopt;
    m_speed = std::nullopt;
    m_heading = std::nullopt;
}
