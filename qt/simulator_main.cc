#include "app_simulator.hh"
#include "ble_client_host.hh"
#include "ble_connection.hh"
#include "ble_server_host.hh"
#include "ble_server_qt.hh"
#include "blitter_host.hh"
#include "buzz_handler.hh"
#include "clock_handler.hh"
#include "empty_watchdog.hh"
#include "filesystem.hh"
#include "gadget_bridge.hh"
#include "geographic_brightness_controller.hh"
#include "gps_reader.hh"
#include "https_client.hh"
#include "input.hh"
#include "job_pool_thread.hh"
#include "king_shark_bms.hh"
#include "nvm_host.hh"
#include "opportunistic_scheduler.hh"
#include "ota_updater.hh"
#include "ota_updater_host.hh"
#include "pm_host.hh"
#include "simulator_mainwindow.hh"
#include "speedometer_handler.hh"
#include "storage.hh"
#include "temperature_monitor.hh"
#include "tile_cache.hh"
#include "time.hh"
#include "traccar_uploader.hh"
#include "trip_compactor.hh"
#include "trip_computer.hh"
#include "trip_recorder.hh"
#include "user_interface.hh"
#include "version.hh"
#include "wgs84_to_osm_point.hh"
#include "wifi_client_host.hh"
#include "wifi_handler.hh"

#include <QApplication>
#include <QCommandLineParser>
#include <QFile>
#include <stdlib.h>

int
main(int argc, char* argv[])
{
    QApplication a(argc, argv);
    QCommandLineParser parser;

    parser.addOptions({
        {{"s", "seed"}, "Random seed", "seed"},
        {{"u", "updated"}, "Set the application updated flag"},
        {{"b", "ble"}, "Use real BLE (e.g., for Gadgetbridge) instead of the demo mode"},
    });

    parser.process(a);

    int seed = 0;
    if (parser.isSet("seed"))
    {
        seed = parser.value("seed").toInt();
    }
    const auto use_ble = parser.isSet("ble");

    auto scheduler = std::make_unique<os::OpportunisticSchedulerThread>();
    scheduler->Start("scheduler");

    ApplicationState application_state;
    PostOffice<MSG::AllMessages> post_office;

    // Before demo mode is set, so that it's a change for the simulator
    auto app_simulator = std::make_unique<AppSimulator>(application_state, post_office);

    // E.g., sent to the phone by GadgetBridge
    application_state.Set<AS::software_version>(std::string(kSoftwareVersion));
    // The host filesystem is always there
    application_state.Set<AS::disk_volume::mounted>(true);
    application_state.Set<AS::wifi::connected>(true);
    application_state.Set<AS::demo_mode>(!use_ble);
    // Stored by VESC, so update to 100km + some random number here
    application_state.Set<AS::odometer>(100 * 1000 + rand() % 2000);

    auto wifi_client = std::make_unique<WifiClientHost>();

    auto ota_updater = std::make_unique<OtaUpdaterHost>(
        false, "Go to http://localhost\nand upload the firmware file");

    MainWindow window(application_state, post_office, *wifi_client, *ota_updater);

    srand(seed);

    auto job_pool = std::make_unique<JobPoolThread>();

    // Devices / helper classes
    std::unique_ptr<BleServerQt> ble_server_qt;
    std::unique_ptr<BleServerHost> ble_server_host;
    if (use_ble)
    {
        // Gadgetbridge recognizes the device as a Bangle.js from the name prefix
        ble_server_qt = std::make_unique<BleServerQt>("Bangle.js radbuzz_qt");
    }
    else
    {
        ble_server_host = std::make_unique<BleServerHost>();
    }
    // Both implement the stack (for BleConnection) and the server (for GadgetBridge)
    hal::IBle& ble = use_ble ? static_cast<hal::IBle&>(*ble_server_qt) : *ble_server_host;
    hal::IBleServer& ble_server =
        use_ble ? static_cast<hal::IBleServer&>(*ble_server_qt) : *ble_server_host;
    auto ble_client = std::make_unique<BleClientHost>();
    auto filesystem = std::make_unique<Filesystem>("./app_data");
    auto https_client = std::make_unique<HttpsClient>();
    auto pm = std::make_unique<PmHost>();
    auto nvm_host = std::make_unique<NvmHost>("nvm.txt");
    auto blitter = std::make_unique<BlitterHost>();
    auto watchdog = std::make_unique<EmptyWatchdog>();

    // Threads
    auto storage = std::make_unique<Storage>(application_state, *nvm_host);
    auto ota_updater_thread =
        std::make_unique<OtaUpdater>(*ota_updater, *watchdog, application_state, post_office);
    auto wifi_handler =
        std::make_unique<WifiHandler>(application_state, post_office, *filesystem, *wifi_client);
    auto input = std::make_unique<Input>(window.GetButtonGpio(), window, window.GetTouch());
    auto trip_computer = std::make_unique<TripComputer>(application_state, post_office);
    auto trip_recorder =
        std::make_unique<TripRecorder>(application_state, post_office, *filesystem);
    auto trip_compactor = std::make_unique<TripCompactor>(post_office, *filesystem);
    // A client of its own, since a client is a single connection, used from one thread
    auto traccar_https_client = std::make_unique<HttpsClient>();
    auto traccar_uploader = std::make_unique<TraccarUploader>(
        application_state, post_office, *filesystem, *traccar_https_client);
    auto tile_cache = std::make_unique<TileCache>(
        application_state, post_office, pm->CreateFullPowerLock(), *filesystem, *https_client);
    // All BLE handling in the same context. The connection first, since it starts the server
    auto ble_pool = std::make_unique<JobPoolThread>();
    ble_pool->AttachPooledThread(std::make_unique<BleConnection>(ble, application_state));
    ble_pool->AttachPooledThread(
        std::make_unique<GadgetBridge>(ble_server, application_state, post_office));
    ble_pool->AttachPooledThread(std::make_unique<KingSharkBms>(application_state, *ble_client));
    auto buzz_handler = std::make_unique<BuzzHandler>(
        window.GetLeftBuzzer(), window.GetRightBuzzer(), application_state);
    auto temperature_monitor = std::make_unique<TemperatureMonitor>(application_state);
    auto clock_handler = std::make_unique<ClockHandler>(application_state, post_office);
    auto brightness_controller = std::make_unique<GeographicBrightnessController>(
        window.GetDisplayBrightness(),
        application_state,
        GeographicBrightnessController::Levels {.night = 10, .dusk = 30, .low_sun = 60, .day = 100},
        HomePositionOrDefault(*application_state.Get<AS::configuration::home_position>()));
    auto user_interface = std::make_unique<UserInterface>(window.GetDisplay(),
                                                          *blitter,
                                                          pm->CreateFullPowerLock(),
                                                          *input, // IInput
                                                          *ota_updater_thread,
                                                          application_state,
                                                          post_office,
                                                          *tile_cache,
                                                          *trip_computer);

    auto speedometer_handler =
        std::make_unique<SpeedometerHandler>(window.GetStepperMotor(), application_state, 6000);

    wifi_handler->Start("wifi_handler");
    input->Start("input");
    ota_updater->Start("ota_updater_host");
    ble_pool->Start("ble");
    buzz_handler->Start("buzz_handler");
    tile_cache->Start("tile_cache");
    user_interface->Start("user_interface");
    speedometer_handler->Start("speedometer_handler");
    trip_recorder->Start("trip_recorder");
    traccar_uploader->Start("traccar_uploader");

    os::Sleep(10ms);
    job_pool->AttachPooledThread(std::move(storage));
    job_pool->AttachPooledThread(std::move(trip_computer));
    job_pool->AttachPooledThread(std::move(ota_updater_thread));
    job_pool->AttachPooledThread(std::move(app_simulator));
    job_pool->AttachPooledThread(std::move(temperature_monitor));
    job_pool->AttachPooledThread(std::move(clock_handler));
    job_pool->AttachPooledThread(std::move(brightness_controller));
    job_pool->AttachPooledThread(std::move(trip_compactor));

    job_pool->Start("job_pool");


    window.show();

    auto out = QApplication::exec();

    // Workaround a hang on exit. The target application never exits
    exit(0);

    return out;
}
