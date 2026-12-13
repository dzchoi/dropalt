#!/usr/bin/env python3
"""Exercise production boot selection and DFU exit with mocked image binding."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / 'main_thread.cpp').read_text()
start = source.index('void* main_thread::dfu_mode(')
end = source.index('void* main_thread::normal_mode(', start)
dfu_mode = source[start:end]
start = source.index('    m_active_mode =', source.index('main_thread::_thread_entry('))
end = source.index('? &normal_mode : &dfu_mode;', start) + len('? &normal_mode : &dfu_mode;')
boot_selection = source[start:end]

mocks = r'''
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <vector>
#define LOG_INFO(...) ((void)0)
#define LED0_OFF ((void)0)
using thread_flags_t = unsigned;
constexpr thread_flags_t FLAG_DTE_ENABLED=1, FLAG_DTE_DISABLED=2,
 FLAG_DTE_READY=4, FLAG_KEY_EVENT=8, FLAG_MODE_TOGGLE=16, FLAG_TIMEOUT=32;
constexpr bool ENABLE_LUA_REPL=false, ENABLE_RGB_LED=false;
constexpr int ZTIMER_MSEC=0, HEARTBEAT_PERIOD_MS=100;
constexpr unsigned RSTC_RCAUSE_NVM=1, RSTC_RCAUSE_SYST=2, RSTC_RCAUSE_POR=4;
struct { struct { unsigned reg; } RCAUSE; } reset_controller;
#define RSTC (&reset_controller)
static std::vector<bool> bind_results;
static std::vector<thread_flags_t> events;
static size_t bind_calls, event_reads;
namespace lua {
 struct global_lua_state {
  static bool bind_rom_image() {
   assert(bind_calls < bind_results.size());
   return bind_results[bind_calls++];
  }
 };
 namespace repl { static void hold() {} }
}
namespace rgb_gcr { static void enable() {} }
namespace main_key_events {
 struct key_event_t { unsigned slot_index; bool is_press; };
 static bool get(key_event_t*) { return false; }
}
static void system_reset() { assert(false); }
static void ztimer_set_timeout_flag(int, int*, int) {}
namespace main_thread {
 static int m_heartbeat_timer;
 static void* (*m_active_mode)(void*);
 void* dfu_mode(void*);
 void* normal_mode(void*) { assert(false); return nullptr; }
}
static thread_flags_t thread_flags_wait_one(thread_flags_t) {
 assert(event_reads < events.size());
 return events[event_reads++];
}
'''
main = r'''
static void prepare(std::vector<bool> results) {
 bind_results=results; bind_calls=event_reads=0;
}
int main() {
 using namespace main_thread;
 reset_controller.RCAUSE.reg=RSTC_RCAUSE_POR;
 prepare({true}); assert(select_boot(false)==&normal_mode && bind_calls==1);
 prepare({false}); assert(select_boot(false)==&dfu_mode && bind_calls==1);
 prepare({}); assert(select_boot(true)==&dfu_mode && bind_calls==0);
 reset_controller.RCAUSE.reg=RSTC_RCAUSE_NVM;
 prepare({}); assert(select_boot(false)==&dfu_mode && bind_calls==0);
 prepare({false,true}); events={FLAG_MODE_TOGGLE,FLAG_MODE_TOGGLE};
 assert(dfu_mode(nullptr)==(void*)&normal_mode);
 assert(bind_calls==2 && event_reads==2); // invalid image stays in DFU
 prepare({true}); events={FLAG_TIMEOUT,FLAG_MODE_TOGGLE};
 assert(dfu_mode(nullptr)==(void*)&normal_mode);
 assert(bind_calls==1 && event_reads==2);
 puts("Mode entry: one bind per activation; invalid images remain in DFU; forced DFU skips binding");
}
'''
with tempfile.TemporaryDirectory() as temp:
    test = Path(temp) / 'mode_entry.cpp'
    test.write_text(mocks + '\n' + dfu_mode +
                    '\nnamespace main_thread { static auto select_boot(bool forced_dfu) {\n' +
                    boot_selection + '\nreturn m_active_mode; } }\n' + main)
    exe = Path(temp) / 'mode_entry'
    subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
