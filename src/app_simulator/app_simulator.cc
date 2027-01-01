#include "app_simulator.hh"

#include "gadget_bridge_navigation.hh"

#include <algorithm>
#include <array>

constexpr auto kDemoPoints = std::array {
    GpsPosition {59.34448824397194f, 18.048003048806464f}, // Heimdalsgatan
    GpsPosition {59.34492700020055f, 18.047580470732395f}, // Frejgatan
    GpsPosition {59.34303874112165f, 18.040212245710048f}, // Karlbergsvägen
    GpsPosition {59.34272140927074f, 18.04018919599673f},  // Birkagatan
    GpsPosition {59.34253335935359f, 18.036355260365138f}, // Rörstrandsgatan
    GpsPosition {59.33990446935914f, 18.03456506597694f},
    GpsPosition {59.339493074700954f, 18.03714663386149f},  // Odengatan
    GpsPosition {59.341581542004775f, 18.045719925944375f}, // Dalagatan
    GpsPosition {59.33623339602869f, 18.05100768322643f},   // Kammakargatan
    GpsPosition {59.33876150433673f, 18.06056584297989f},   // Sveavägen
    GpsPosition {59.34144749328525f, 18.057952402370162f},  // Kungstensgatan
    GpsPosition {59.342521920042095f, 18.062008190153417f}, // Tulegatan
    GpsPosition {59.34576987607082f, 18.058847632172643f},  // Surbrunnsgatan
    GpsPosition {59.343587302327386f, 18.05035595491337f},  // Norrtullsgatan
    GpsPosition {59.344320209245744f, 18.049578349479926f}, // Vidargatan
    GpsPosition {59.344035594051334f, 18.04844603382281f},  // Heimdalsgatan
};

constexpr auto kStreets = std::array {
    "Mariehemsvägen",
    "Björnvägen",
    "Tunavägen",
    "Kämnärsvägen",
    "Willy-Andreas Allé",
    "Lindblomsvägen",
    "Östra Hamngatan",
    "Östra Prinsgatan",
    "Skeppargatan",
    "Vävar Johans gata",
    "Birkagatan",
    "Heimdalsgatan",
    "Sankt Mickelsgatan",
    "Braxvägen",
};

// 04:20 and 21:10 in Stockholm on 2015-07-31, the first demo day
constexpr uint32_t kDemoSunrise = 1438309200;
constexpr uint32_t kDemoSunset = 1438369800;

AppSimulator::AppSimulator(ApplicationState& app_state, PostOffice<MSG::AllMessages>& post_office)
    : m_application_state(app_state)
    , m_post_office(post_office)
    , m_state_listener(m_application_state.AttachListener<AS::demo_mode>(*this))
    , m_state_cache(m_application_state)
    , m_bresenham(*Wgs84ToOsmPoint(kDemoPoints[0], kDefaultZoom),
                  *Wgs84ToOsmPoint(kDemoPoints[1], kDefaultZoom))
    , m_bresenham_iterator(m_bresenham.begin())
    , m_target_heading(m_bresenham.GetHeading())
    , m_heading(m_target_heading)
{
    static_assert(kDemoPoints.size() >= 2, "At least two points are required for the demo route");
    for (auto& point : kDemoPoints)
    {
        m_demo_route.push_back(*Wgs84ToOsmPoint(point, kDefaultZoom));
    }
    auto it = m_demo_route.begin();
    m_current_point = *it;
    m_next_point = ++it;

    SetupStreetOrder();
}

void
AppSimulator::SetupStreetOrder()
{
    for (auto& street : kStreets)
    {
        m_streets.push_back(street);
    }

    std::ranges::shuffle(m_streets, m_random_engine);

    // In meters
    m_distance_left = 500;
}

void
AppSimulator::SetNextWeather()
{
    Weather weather {};

    weather.location = "Stockholm";
    weather.updated = m_utc;
    weather.sunrise = kDemoSunrise;
    weather.sunset = kDemoSunset;
    weather.valid = true;
    weather.condition = m_weather_condition;
    weather.temperature = static_cast<int8_t>(static_cast<int>(m_random_engine() % 40) - 10);
    m_application_state.Set<AS::weather>(std::move(weather));

    m_weather_condition =
        static_cast<WeatherCondition>(std::to_underlying(m_weather_condition) + 1);
    if (m_weather_condition == WeatherCondition::kValueCount)
    {
        m_weather_condition = WeatherCondition::kClear;
    }
}

std::optional<milliseconds>
AppSimulator::OnActivation()
{
    auto& co = m_state_cache.Pull();

    auto demo_active = co.Get<AS::demo_mode>();
    co.OnChangedValue<AS::demo_mode>([this](auto old, auto now) {
        const auto turned_off = old == true && now == false;
        if (turned_off)
        {
            // Disable navigation, BMS data and the weather
            printf("Navigation deactivated\n");
            m_application_state.Set<AS::navigation::active>(false);
            m_application_state.Set<AS::bms_data>(BmsData {});
            m_application_state.Set<AS::weather>(Weather {});
        }
        else
        {
            m_utc = m_application_state.Get<AS::demo::next_start_utc>();
            m_application_state.Set<AS::demo::next_start_utc>(m_utc + kTimeBetweenStarts.count());
            SetNextWeather();
        }

        // A demo trip is only kept by resetting it in demo mode, so that demo mode can be used
        // without uploading the trips. A real trip is kept when demo mode is turned on
        m_post_office.Send(MSG::reset_trip {.keep_recorded_trip = !turned_off});
    });

    if (demo_active == false)
    {
        // Wait until demo mode is changed
        return std::nullopt;
    }

    const auto previous_distance_left = m_distance_left;

    auto qw = m_application_state.CheckoutQueuedWriter<AS::navigation::turn_symbol,
                                                       AS::navigation::next_street,
                                                       AS::navigation::distance_to_next,
                                                       AS::gps::position,
                                                       AS::pixel_position,
                                                       AS::gps::status,
                                                       AS::gps::utc,
                                                       AS::controller_temperature,
                                                       AS::battery::soc,
                                                       AS::bms_data>();
    if (m_bresenham_iterator != m_bresenham.end())
    {
        m_current_point = *m_bresenham_iterator;
        ++m_bresenham_iterator;
    }
    else
    {
        ++m_next_point;
        if (m_next_point == m_demo_route.end())
        {
            m_next_point = m_demo_route.begin();
        }

        m_bresenham = Bresenham<Point>(m_current_point, *m_next_point);
        m_bresenham_iterator = m_bresenham.begin();
        m_target_heading = m_bresenham.GetHeading();

        m_streets.pop_back();
        if (m_streets.empty())
        {
            SetupStreetOrder();
        }
        qw.Set<AS::navigation::turn_symbol>(m_turn_symbol);
        m_turn_symbol = static_cast<TurnSymbol>(std::to_underlying(m_turn_symbol) + 1);
        if (m_turn_symbol == TurnSymbol::kValueCount)
        {
            m_turn_symbol = TurnSymbol::kNone;
        }
        SetNextWeather();
    }
    m_distance_left = MetersBetweenPoints(m_current_point, *m_next_point);

    const auto odometer_delta = std::max<int32_t>(0, previous_distance_left - m_distance_left);

    auto ps = m_application_state.CheckoutPartialSnapshot<AS::odometer,
                                                          AS::wh_consumed,
                                                          AS::wh_regenerated,
                                                          AS::speed,
                                                          AS::can_bus_active,
                                                          AS::current_power_w,
                                                          AS::navigation::active,
                                                          AS::trip::max_speed>();

    qw.Set<AS::navigation::next_street>(std::string(m_streets.back()));
    qw.Set<AS::navigation::distance_to_next>(gadget_bridge::RoundDistance(m_distance_left));

    // Always navigating in demo mode
    ps.Set<AS::navigation::active>(true);
    ps.Set<AS::can_bus_active>(true);
    ps.GetWritableReference<AS::odometer>() += odometer_delta;
    ps.GetWritableReference<AS::wh_consumed>() += (2.001f + (m_random_engine() % 5)) * 0.01f;
    ps.GetWritableReference<AS::wh_regenerated>() += 0.00101f;
    auto& speed = ps.GetWritableReference<AS::speed>();

    const int current_speed = speed;

    // Also simulate the speedometer bottoming out
    constexpr auto kMaxSpeed = 70;
    if (speed != m_target_speed)
    {
        auto sign = speed < m_target_speed ? 1 : -1;
        speed = static_cast<uint8_t>(
            std::clamp(speed + sign * static_cast<uint8_t>(m_random_engine() % 3), 0, kMaxSpeed));

        ps.GetWritableReference<AS::trip::max_speed>() =
            std::max(m_application_state.Get<AS::trip::max_speed>(), speed);
    }
    else
    {
        m_target_speed = m_random_engine() % kMaxSpeed;
    }
    const int speed_delta = static_cast<int>(speed) - current_speed;
    constexpr int kWattsPerKmh = 20;
    auto target_power = static_cast<int>(speed) * kWattsPerKmh;

    if (speed_delta < 0)
    {
        target_power = -target_power;
    }
    constexpr int kPowerRampStepW = 20;
    auto& current_power = ps.GetWritableReference<AS::current_power_w>();
    int next_power = static_cast<int>(current_power);

    if (next_power < target_power)
    {
        next_power = std::min(next_power + kPowerRampStepW, target_power);
    }
    else if (next_power > target_power)
    {
        next_power = std::max(next_power - kPowerRampStepW, target_power);
    }

    if (m_heading != m_target_heading)
    {
        auto sign = (m_heading < m_target_heading) ? 1 : -1;
        m_heading += sign * std::min(static_cast<uint16_t>(std::abs(m_heading - m_target_heading)),
                                     static_cast<uint16_t>(1));
    }

    if (m_soc == 0)
    {
        // Move upwards
        m_soc_delta = 1;
    }
    else if (m_soc == 100)
    {
        // Move downwards
        m_soc_delta = -1;
    }
    m_soc = std::clamp(m_soc + m_soc_delta, 0, 100);


    current_power = static_cast<int16_t>(next_power);

    GpsData mangled;

    mangled.position = OsmPointToWgs84(m_current_point);
    mangled.heading = m_heading;
    mangled.speed = speed + rand() % 2 - 1;

    auto controller_temperature = speed + 20; // Silly, yes
    BmsData bms = {
        .valid = true,
        .soc = m_soc,
        .highest_cell_temp = static_cast<uint8_t>(27 + rand() % 2),
        .bms_temperature = static_cast<uint8_t>(25 + rand() % 2),
    };

    qw.Set<AS::gps::position>(mangled);
    qw.Set<AS::pixel_position>(m_current_point);
    qw.Set<AS::gps::status>(GpsStatus::kPositionValid);
    // A second per step, so that time runs faster than in reality
    qw.Set<AS::gps::utc>(++m_utc);
    qw.Set<AS::controller_temperature>(controller_temperature);
    qw.Set<AS::battery::soc>(m_soc);
    qw.Set<AS::bms_data>(bms);

    return 50ms +
           milliseconds(150 - static_cast<uint32_t>(speed / static_cast<float>(kMaxSpeed) * 150));
}
