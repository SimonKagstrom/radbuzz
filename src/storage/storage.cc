#include "storage.hh"

#include "split_string.hh"

#include <algorithm>
#include <ranges>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
std::string
TrimAtFirstNul(std::string_view input)
{
    const auto nul_pos = input.find('\0');
    if (nul_pos == std::string_view::npos)
    {
        return std::string(input);
    }

    return std::string(input.substr(0, nul_pos));
}

} // namespace

using Conf = AS::configuration;

template <typename S>
struct Setting
{
    using Parameter = S;
    using Type = AS::storage::value_type_of<S>;

    static constexpr auto kDefaultValue = static_cast<Type>(AS::DefaultValue<S>());

    uint32_t key;
};

// The keys must never change, since they are what is stored in the NVM. Characters, which
// are stored by the same names as when the keys were strings (see ToNvmKeyName())
constexpr auto kSettings = std::tuple {
    Setting<Conf::max_speedometer_speed> {'M'},
    Setting<Conf::profile> {'6'},
    Setting<Conf::battery_cell_series> {'B'},
    Setting<Conf::battery_amp_hours> {'A'},
    Setting<Conf::wh_per_km_for_range_estimation> {'R'},
    Setting<Conf::speedometer_type> {'S'},
    Setting<Conf::max_watts> {'P'},
    Setting<Conf::recent_power_distance> {'4'},
    Setting<Conf::histogram_mode> {'5'},
    Setting<Conf::rotate_map> {'r'},
    Setting<Conf::tile_style> {'T'},
    Setting<Conf::show_gps_speed> {'G'},
    Setting<Conf::show_clock> {'c'},
    Setting<Conf::show_speech_bubbles> {'b'},
    Setting<Conf::controller_overheat_temperature> {'0'},
    Setting<Conf::motor_overheat_temperature> {'1'},
    Setting<Conf::bms_overheat_temperature> {'2'},
    Setting<Conf::cell_overheat_temperature> {'3'},
    Setting<AS::wifi::ssid_file_hash> {'h'},
    Setting<AS::demo::next_start_utc> {'d'},
    Setting<AS::traccar::configuration_file_hash> {'t'},
    Setting<AS::traccar::last_sent_utc> {'u'},
    Setting<Conf::brightness_mode> {'L'},
};

// Not plain configuration values, handled separately
constexpr uint32_t kHomeXPositionKey = 'x';
constexpr uint32_t kHomeYPositionKey = 'y';
constexpr uint32_t kWifiNetworksKey = 'W';
constexpr uint32_t kWhConsumedKey = 'C';
constexpr uint32_t kWhRegeneratedKey = 'g';
constexpr uint32_t kTimezoneKey = 'Z';
constexpr uint32_t kTraccarUrlKey = 'U';
constexpr uint32_t kTraccarIdKey = 'I';
constexpr uint32_t kTraccarDemoIdKey = 'D';

// UTC-12 to UTC+14 (Kiribati), in minutes
constexpr int16_t kMinTimezone = -12 * 60;
constexpr int16_t kMaxTimezone = 14 * 60;

template <typename Function>
constexpr void
ForEachSetting(Function&& function)
{
    std::apply([&function](const auto&... setting) { (function(setting), ...); }, kSettings);
}

consteval bool
KeysAreUnique()
{
    std::vector<uint32_t> keys {kHomeXPositionKey,
                                kHomeYPositionKey,
                                kWifiNetworksKey,
                                kWhConsumedKey,
                                kWhRegeneratedKey,
                                kTimezoneKey,
                                kTraccarUrlKey,
                                kTraccarIdKey,
                                kTraccarDemoIdKey};
    ForEachSetting([&keys](const auto& setting) { keys.push_back(setting.key); });

    std::ranges::sort(keys);
    return std::ranges::adjacent_find(keys) == keys.end();
}
static_assert(KeysAreUnique(), "NVM keys must be unique");

template <typename T>
bool
IsValid(T value)
{
    if constexpr (std::is_enum_v<T>)
    {
        // E.g., a corrupt NVM
        return std::to_underlying(value) < std::to_underlying(T::kValueCount);
    }

    return true;
}

Storage::Storage(ApplicationState& application_state, hal::INvm& nvm)
    : m_application_state(application_state)
    , m_nvm(nvm)
    , m_state_listener(m_application_state.AttachListener<AS::configuration,
                                                          AS::wifi::networks,
                                                          AS::wifi::ssid_file_hash,
                                                          AS::demo,
                                                          AS::traccar,
                                                          AS::is_moving,
                                                          AS::timezone>(*this))
    , m_state_cache(m_application_state)
{
    LoadFromNvm();

    // What the NVM contains. In the constructor, since other threads (started before this one)
    // can change the configuration before OnStartup()
    m_state_cache.Pull();
}

void
Storage::LoadFromNvm()
{
    auto qw = m_application_state.CheckoutQueuedWriter<AS::configuration,
                                                       AS::wifi::networks,
                                                       AS::wifi::ssid_file_hash,
                                                       AS::demo,
                                                       AS::traccar,
                                                       AS::wh_consumed,
                                                       AS::wh_regenerated,
                                                       AS::timezone>();

    ForEachSetting([this, &qw](const auto& setting) {
        using S = std::remove_cvref_t<decltype(setting)>;

        auto value = m_nvm.Get<typename S::Type>(setting.key).value_or(S::kDefaultValue);
        qw.Set<typename S::Parameter>(IsValid(value) ? value : S::kDefaultValue);
    });

    qw.Set<Conf::home_position>({m_nvm.Get<int32_t>(kHomeXPositionKey).value_or(0),
                                 m_nvm.Get<int32_t>(kHomeYPositionKey).value_or(0),
                                 kDefaultZoom});

    // Set the stored consumed/regen values
    qw.Set<AS::wh_consumed>(m_nvm.Get<float>(kWhConsumedKey).value_or(0.0f));
    qw.Set<AS::wh_regenerated>(m_nvm.Get<float>(kWhRegeneratedKey).value_or(0.0f));

    // From the phone, so that the local time is right also before it has connected
    auto timezone = m_nvm.Get<int16_t>(kTimezoneKey).value_or(0);
    qw.Set<AS::timezone>(timezone >= kMinTimezone && timezone <= kMaxTimezone ? timezone : 0);

    qw.Set<AS::traccar::configuration>({
        .url = TrimAtFirstNul(m_nvm.Get<std::string>(kTraccarUrlKey).value_or("")),
        .id = TrimAtFirstNul(m_nvm.Get<std::string>(kTraccarIdKey).value_or("")),
        .demo_id = TrimAtFirstNul(m_nvm.Get<std::string>(kTraccarDemoIdKey).value_or("")),
    });

    auto networks = m_nvm.Get<std::string>(kWifiNetworksKey);
    if (networks)
    {
        WifiSsidData wifi_data;
        for (auto network : SplitString(*networks, '^'))
        {
            // Not SplitString, since the password can be empty (or contain '@')
            auto separator = network.find('@');
            if (separator == std::string_view::npos)
            {
                continue;
            }

            auto ssid = TrimAtFirstNul(network.substr(0, separator));
            auto password = TrimAtFirstNul(network.substr(separator + 1));

            wifi_data.networks.push_back({ssid, password});
        }
        qw.Set<AS::wifi::networks>(std::move(wifi_data));
    }
}

std::optional<milliseconds>
Storage::OnActivation()
{
    auto& co = m_state_cache.Pull();

    // Mark as true if demo mode has been active, to not ruin the stored consumption values
    m_tainted_by_demo_mode |= m_application_state.Get<AS::demo_mode>();
    auto do_commit = false;

    co.OnNewValue<AS::is_moving>([this, &do_commit](auto is_moving) {
        if (!is_moving)
        {
            if (m_tainted_by_demo_mode)
            {
                printf("Demo mode has been active, not saving consumption values to NVM\n");
            }
            else
            {
                m_nvm.Set<float>(kWhConsumedKey, m_application_state.Get<AS::wh_consumed>());
                m_nvm.Set<float>(kWhRegeneratedKey, m_application_state.Get<AS::wh_regenerated>());

                do_commit = true;
            }
        }
    });

    // Only on actual changes, although the phone sends it on every connect
    co.OnNewValue<AS::timezone>([this, &do_commit](auto timezone) {
        m_nvm.Set<int16_t>(kTimezoneKey, timezone);
        do_commit = true;
    });

    ForEachSetting([this, &co, &do_commit](const auto& setting) {
        using S = std::remove_cvref_t<decltype(setting)>;

        co.OnNewValue<typename S::Parameter>([this, &setting, &do_commit](auto value) {
            m_nvm.Set(setting.key, value);
            do_commit = true;
        });
    });

    co.OnNewValue<Conf::home_position>([this, &do_commit](const auto& home_position) {
        m_nvm.Set<int32_t>(kHomeXPositionKey, home_position.x);
        m_nvm.Set<int32_t>(kHomeYPositionKey, home_position.y);
        do_commit = true;
    });

    co.OnNewValue<AS::wifi::networks>([this, &do_commit](const auto& known_networks) {
        std::string networks;
        for (const auto& network : known_networks.networks)
        {
            const auto ssid = TrimAtFirstNul(network.ssid);
            const auto password = TrimAtFirstNul(network.password);
            if (!networks.empty())
            {
                networks += "^";
            }
            networks += ssid + "@" + password;
        }
        m_nvm.Set<std::string>(kWifiNetworksKey, networks);
        do_commit = true;
    });

    co.OnNewValue<AS::traccar::configuration>([this, &do_commit](const auto& traccar) {
        m_nvm.Set<std::string>(kTraccarUrlKey, traccar.url);
        m_nvm.Set<std::string>(kTraccarIdKey, traccar.id);
        m_nvm.Set<std::string>(kTraccarDemoIdKey, traccar.demo_id);
        do_commit = true;
    });

    if (do_commit)
    {
        printf("Writing to NVM...\n");
        m_nvm.Commit();
    }

    return std::nullopt;
}
