#include "ble_connection.hh"
#include "ble_server_stub.hh"
#include "job_pool_thread.hh"
#include "test.hh"
#include "thread_fixture.hh"

namespace
{

class Fixture : public ThreadFixture
{
public:
    Fixture()
    {
        ble_pool.AttachPooledThread(std::make_unique<BleConnection>(srv, state));
        SetThread(&ble_pool);
    }

    BleServerStub srv;
    ApplicationState state;

    JobPoolThread ble_pool;
};

} // namespace

TEST_SUITE_BEGIN("ble_connection");

TEST_CASE_FIXTURE(Fixture, "the BLE connection state is tracked")
{
    ble_pool.Start("ble");
    RunLoopWhileReady();
    REQUIRE(state.Get<AS::bluetooth_connected>() == false);

    WHEN("the phone connects")
    {
        srv.SetConnected(true);
        RunLoopWhileReady();

        THEN("the state is updated")
        {
            CHECK(state.Get<AS::bluetooth_connected>() == true);
        }

        AND_WHEN("it disconnects")
        {
            srv.SetConnected(false);
            RunLoopWhileReady();

            THEN("the state is updated again")
            {
                CHECK(state.Get<AS::bluetooth_connected>() == false);
            }
        }
    }
}

TEST_CASE_FIXTURE(Fixture, "the BLE server is polled only if it needs it")
{
    GIVEN("a server which needs polling")
    {
        srv.poll_interval = 20ms;
        ble_pool.Start("ble");
        RunLoopWhileReady();

        WHEN("time passes")
        {
            const auto polls = srv.polls;
            AdvanceTimeAndRunLoop(200ms);

            THEN("it's polled periodically")
            {
                CHECK(srv.polls - polls >= 10);
            }
        }
    }

    GIVEN("a server which notifies instead")
    {
        ble_pool.Start("ble");
        RunLoopWhileReady();
        REQUIRE(srv.notifier);

        WHEN("time passes")
        {
            const auto polls = srv.polls;
            AdvanceTimeAndRunLoop(10s);

            THEN("it isn't polled, and the thread doesn't wake up")
            {
                CHECK(srv.polls == polls);
                CHECK(NextWakeupTime() == std::nullopt);
            }
        }

        WHEN("the server notifies")
        {
            const auto polls = srv.polls;
            srv.notifier->Notify();
            RunLoopWhileReady();

            THEN("the events are handled")
            {
                CHECK(srv.polls == polls + 1);
            }
        }
    }
}

TEST_SUITE_END();
