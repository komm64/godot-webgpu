#include <cstdint>
#include <emscripten.h>

extern "C" {
int probe_wait_readback(uint32_t value);
void probe_report(int value, int expected);
}

extern "C" EMSCRIPTEN_KEEPALIVE void side_entry() {
  constexpr uint32_t kExpected = 0xC0FFEEu;
  int last_value = -1;
  for (int i = 0; i < 3; ++i) {
    last_value = probe_wait_readback(kExpected);
    if (last_value != static_cast<int>(kExpected)) {
      break;
    }
  }
  probe_report(last_value, static_cast<int>(kExpected));
}
