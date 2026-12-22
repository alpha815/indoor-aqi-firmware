#pragma once
// Rollback protection for firmware updates.
//
// After an update the bootloader starts the new image as "pending verify". This class keeps
// it pending until the app has been healthy (the caller decides, e.g. Wi-Fi up so the device
// can still be updated) for confirmMs without interruption, then marks it valid. If that
// doesn't happen within giveUpMs of boot, it marks the image invalid and reboots into the
// previous one. A reset while still pending (crash, watchdog, power loss) also rolls back.
//
// Linking this class makes the core leave the verification to it (verifyRollbackLater()).
// Images flashed over USB are never pending: run() does nothing for them.

#include <stdint.h>

class OtaGuard
{
public:
  enum class State : uint8_t
  {
    None,      // not started from an update
    Pending,   // waiting to be confirmed
    Confirmed, // confirmed in this boot
  };

  void begin(uint32_t confirmMs, uint32_t giveUpMs);
  void run(bool healthy);

  State state() const { return _state; }
  static const char *stateName(State s);

private:
  State _state = State::None;
  uint32_t _confirmMs = 0;
  uint32_t _giveUpMs = 0;
  uint32_t _healthySinceMs = 0;
  bool _healthy = false;
};
