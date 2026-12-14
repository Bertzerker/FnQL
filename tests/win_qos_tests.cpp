// Standalone Windows x64 tests. No changes to the host process power policy.
#include "../code/win32/win_qos.hpp"
#include <cstdio>
#include <cstdlib>

using Policy = fnql::win::ClientPowerPolicy;
using Result = Policy::Result;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #test); std::exit(1); } } while (0)

static Policy::State observed;
static unsigned reads, writes;
static bool failRead, failWrite;

static BOOL WINAPI ReadPolicy( HANDLE process, int type, void *data, DWORD size ) {
	CHECK( process == GetCurrentProcess() && type == 4 && size == sizeof(observed) );
	auto *value = static_cast<Policy::State *>(data);
	CHECK( value->version == 1 );
	++reads;
	if ( failRead ) return FALSE;
	*value = observed;
	return TRUE;
}

static BOOL WINAPI WritePolicy( HANDLE process, int type, void *data, DWORD size ) {
	CHECK( process == GetCurrentProcess() && type == 4 && size == sizeof(observed) );
	++writes;
	if ( failWrite ) return FALSE;
	observed = *static_cast<Policy::State *>(data);
	CHECK( observed.version == 1 );
	return TRUE;
}

int main() {
	Policy unavailable( nullptr, WritePolicy );
	CHECK( unavailable.Update(true, 0) == Result::Unavailable );
	CHECK( !unavailable.NeedsUpdate(true) );
	CHECK( unavailable.Update(false, 10) == Result::Unchanged );
	Policy policy( ReadPolicy, WritePolicy );
	CHECK( !policy.NeedsUpdate(false) && policy.Update(false, 10) == Result::Unchanged );
	CHECK( reads == 0 && writes == 0 );

	// Automatic, explicit EcoQoS, explicit HighQoS. Preserve the timer bit,
	// including changes to it that occur between enabling and restoring.
	const Policy::State initial[] = {{1,4,4}, {1,5,5}, {1,5,4}};
	for ( auto start : initial ) {
		observed = start;
		CHECK( policy.NeedsUpdate(true) && policy.Update(true, 100) == Result::Enabled );
		CHECK( observed.control == 5 && observed.flags == 4 );
		for ( DWORD i = 0; i < 500; ++i ) {
			CHECK( !policy.NeedsUpdate(true) && policy.Update(true, 110+i) == Result::Unchanged );
		}
		observed.control = 1;
		observed.flags = 0;
		CHECK( policy.Update(false, 700) == Result::Restored );
		CHECK( observed.control == (start.control & 1) && observed.flags == (start.flags & 1) );
	}
	CHECK( reads == 6 && writes == 6 );

	observed = {1,0,0};
	failRead = true;
	CHECK( policy.Update(true, 1000) == Result::Failed && writes == 6 );
	CHECK( !policy.NeedsUpdate(true) && policy.Update(false, 1010) == Result::Unchanged );
	failRead = false;
	failWrite = true;
	CHECK( policy.Update(true, 1020) == Result::Failed && observed.control == 0 );
	CHECK( !policy.NeedsUpdate(true) && policy.Update(false, 1030) == Result::Unchanged );
	failWrite = false;

	// Failed restoration is rate limited across GetTickCount wraparound.
	CHECK( policy.Update(true, 1100) == Result::Enabled );
	failWrite = true;
	const DWORD then = 0xfffffff0u;
	CHECK( policy.Update(false, then) == Result::Failed && policy.NeedsUpdate(false) );
	const auto count = writes;
	CHECK( policy.Update(false, then+4999u) == Result::Unchanged && writes == count );
	failWrite = false;
	CHECK( policy.Update(false, then+5000u) == Result::Restored && observed.control == 0 );
	CHECK( !policy.NeedsUpdate(false) );

	// Restoring the window before a retry must not overwrite the saved policy.
	CHECK( policy.Update(true, 6000) == Result::Enabled );
	failRead = true;
	CHECK( policy.Update(false, 6100) == Result::Failed );
	CHECK( policy.Update(true, 6200) == Result::Unchanged && !policy.NeedsUpdate(true) );
	failRead = false;
	CHECK( policy.Update(false, 6300) == Result::Restored && observed.control == 0 );
	std::puts("Windows client QoS tests passed");
}
