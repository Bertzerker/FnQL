// Process-local scheduling for the Windows client. Keep the binary loadable
// on systems without the power throttling APIs, including older SDK targets.
#pragma once

#include <windows.h>

namespace fnql::win {

class ClientPowerPolicy {
public:
	// ProcessPowerThrottling, version 1. Some supported SDK targets hide
	// PROCESS_POWER_THROTTLING_STATE and its enum behind version guards.
	struct State {
		ULONG version;
		ULONG control;
		ULONG flags;
	};
	using Access = BOOL (WINAPI *)( HANDLE, int, void *, DWORD );

	enum class Result { Unchanged, Enabled, Restored, Unavailable, Failed };

	ClientPowerPolicy( Access read, Access write ) : read_( read ), write_( write ) {}

	Result Update( bool enable, DWORD now ) {
		if ( enable == requested_ && ( !retry_ || now - lastAttempt_ < 5000 ) ) {
			return Result::Unchanged;
		}
		const bool retrying = retry_ && enable == requested_;
		requested_ = enable;
		retry_ = false;
		if ( enable == applied_ ) {
			return Result::Unchanged;
		}
		if ( !read_ || !write_ ) {
			return Result::Unavailable;
		}

		constexpr int powerThrottling = 4;
		constexpr ULONG executionSpeed = 1;
		State policy = { 1, 0, 0 };
		HANDLE process = GetCurrentProcess();
		if ( read_( process, powerThrottling, &policy, sizeof( policy ) ) ) {
			// Only own the execution-speed bit. Preserve the timer policy,
			// including changes another component made while we were active.
			const State before = policy;
			if ( enable ) {
				policy.control |= executionSpeed;
				policy.flags &= ~executionSpeed;
			} else {
				policy.control = (policy.control & ~executionSpeed) | (saved_.control & executionSpeed);
				policy.flags = (policy.flags & ~executionSpeed) | (saved_.flags & executionSpeed);
			}
			if ( write_( process, powerThrottling, &policy, sizeof( policy ) ) ) {
				if ( enable ) {
					saved_ = before;
				}
				applied_ = enable;
				return enable ? Result::Enabled : Result::Restored;
			}
		}

		// Avoid repeating unsupported requests every frame. If restoring
		// failed, keep trying at a low rate without losing the saved state.
		retry_ = !enable;
		lastAttempt_ = now;
		return retrying ? Result::Unchanged : Result::Failed;
	}

	bool NeedsUpdate( bool enable ) const { return enable != requested_ || retry_; }

private:
	Access read_, write_;
	State saved_ = {};
	bool applied_ = false;
	bool requested_ = false;
	bool retry_ = false;
	DWORD lastAttempt_ = 0;
};

} // namespace fnql::win
