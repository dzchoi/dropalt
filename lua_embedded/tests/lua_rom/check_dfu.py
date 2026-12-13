#!/usr/bin/env python3
"""Exercise the DFU transfer handlers with flash, log, and USB mocks."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root/'usb/usb_dfu.cpp').read_text()

def function(name):
    start = source.index('static int '+name+'(')
    opening = source.index('{',start)
    depth = 1
    end = opening+1
    while depth:
        depth += (source[end]=='{') - (source[end]=='}')
        end += 1
    return source[start:end]

mocks = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <vector>
#include <cstdio>
#define likely(condition) (condition)
#define unlikely(condition) (condition)
static void LOG_DEBUG(const char *, ...) {}
constexpr size_t DEFAULT_XFER_SIZE=512, RIOTBOOT_FLASHWRITE_SKIPLEN=4;
constexpr uint32_t RIOTBOOT_MAGIC=0x544f4952;
constexpr size_t SLOT0_LEN=0x1c000, RIOTBOOT_HDR_LEN=0x400;
struct riotboot_hdr_t { uint32_t magic_number, version, start_addr, chksum; };
static uint8_t transfer_buffer[DEFAULT_XFER_SIZE];
static size_t transfer_size;
enum State { USB_DFU_STATE_DFU_IDLE, USB_DFU_STATE_DFU_DL_IDLE,
 USB_DFU_STATE_DFU_DL_BUSY, USB_DFU_STATE_DFU_DL_SYNC,
 USB_DFU_STATE_DFU_MANIFEST_SYNC, USB_DFU_STATE_DFU_ERROR, USB_DFU_STATE_DFU_UP_IDLE };
struct Endpoint { size_t len; };
struct usbus_control_handler_t { Endpoint *in; };
struct usbus_t { usbus_control_handler_t *control; };
struct usb_setup_t { size_t length; int value=0; };
struct reader_state_t {};
struct Writer { size_t offset; };
struct usbus_dfu_device_t { State dfu_state; int skip_signature, selected_slot; Writer writer; };
struct dfu_get_status_pkt_t { int status, timeout, state, string; };
constexpr int bwPollTimeout=10;
static bool stopped, disabled;
static int erases, mode_requests, writes, finishes;
static std::vector<uint8_t> packet, flashed;
static size_t upload_offset;
namespace main_thread {
 bool is_dfu_mode() { return stopped; }
 void signal_mode_toggle() { ++mode_requests; }
}
namespace matrix_thread {
 void disable() { disabled=true; }
 void enable() { disabled=false; }
}
static void riotboot_flashwrite_init_raw(Writer *w,int,size_t offset) {
 assert(stopped); ++erases; w->offset=offset;
}
static void riotboot_flashwrite_init(Writer *w,int slot) { riotboot_flashwrite_init_raw(w,slot,4); }
static int riotboot_flashwrite_putbytes(Writer *w,const uint8_t *data,size_t n,bool) {
 assert(stopped); ++writes; w->offset+=n; flashed.insert(flashed.end(),data,data+n); return 0;
}
static int riotboot_flashwrite_flush(Writer *) { assert(stopped); return 0; }
static int riotboot_flashwrite_finish(Writer *) { ++finishes; return 0; }
static const uint8_t *usbus_control_get_out_data(usbus_t *,size_t *n) {
 *n=packet.size(); return packet.data();
}
static void log_reader_prep(reader_state_t *) { upload_offset=0; }
static size_t log_reader_read(reader_state_t *,char *buffer,size_t size) {
 size_t count=std::min<size_t>(70,size);
 std::memset(buffer,'L',count);
 return count;
}
static size_t usbus_control_slicer_put_bytes(usbus_t *usbus,uint8_t *data,size_t size) {
 if (data!=transfer_buffer) return size; // GETSTATUS reply
 assert(size==70);
 size_t count=std::min(usbus->control->in->len,size-upload_offset);
 for (size_t i=0;i<count;i++) assert(data[upload_offset+i]=='L');
 upload_offset+=count;
 return count;
}
'''
main = r'''
int main() {
 {
  stopped=true; flashed.clear();
  Endpoint endpoint={64};
  usbus_control_handler_t control={&endpoint};
  usbus_t usbus={&control};
  usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
  usb_setup_t upload={512}, download={16};
  assert(dfu_upload_handler(&usbus,&dfu,&upload)==1 && upload_offset==64);
  assert(dfu_upload_handler(&usbus,&dfu,&upload)==1 && upload_offset==70);
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_IDLE);
  assert(dfu_dnload_handler(&usbus,&dfu,&download)==1);
  packet.assign(16,0x5a);
  assert(dfu_dnload_handler(&usbus,&dfu,&download)==1);
  assert(dfu_upload_handler(&usbus,&dfu,&upload)==-1);
  assert(dfu_getstatus_handler(&usbus,&dfu,nullptr)==1);
  assert(flashed==packet);
  assert(dfu_abort_handler(&usbus,&dfu,nullptr)==1);
  assert(dfu_upload_handler(&usbus,&dfu,&upload)==1 && upload_offset==64);
  assert(dfu_upload_handler(&usbus,&dfu,&upload)==1 && upload_offset==70);
 }
 for (bool headered : {false,true}) {
  stopped=false; disabled=false;
  erases=mode_requests=writes=finishes=0; flashed.clear();
  usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
  constexpr uint32_t image_size=RIOTBOOT_HDR_LEN+64;
  usb_setup_t setup={512};
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  assert(disabled && mode_requests==1 && erases==0);
  std::vector<uint8_t> first(512,0x5a);
  if(headered) {
   riotboot_hdr_t header={RIOTBOOT_MAGIC,0,image_size-RIOTBOOT_HDR_LEN,0};
   std::memcpy(first.data(),&header,sizeof(header));
  }
  for(size_t i=0;i<512;i+=64) {
   packet.assign(first.begin()+i,first.begin()+i+64);
   assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
   assert(erases==0 && writes==0);
  }
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_DL_BUSY && erases==0);
  stopped=true; // main_thread has returned from normal_mode after lua_close().
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  assert(erases==1 && writes==1 && dfu.dfu_state==USB_DFU_STATE_DFU_DL_IDLE);
  assert(flashed==std::vector<uint8_t>(first.begin()+(headered?4:0),first.end()));
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1 && erases==1 && writes==1);
  for (size_t offset=512; offset<image_size; offset+=64) {
   usb_setup_t next={64};
   assert(dfu_dnload_handler(nullptr,&dfu,&next)==1);
   packet.assign(64,0x3c);
   assert(dfu_dnload_handler(nullptr,&dfu,&next)==1);
   assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  }
  usb_setup_t end={0};
  assert(dfu_dnload_handler(nullptr,&dfu,&end)==1);
  assert(finishes==(headered?1:0) && mode_requests==(headered?2:1));
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_MANIFEST_SYNC && disabled);
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_IDLE && !disabled);
  assert(mode_requests==(headered?2:1));
  stopped=!headered; // A valid Lua ROM image has resumed normal mode.
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  assert(mode_requests==(headered?3:1));
 }
 // Both formats share the full-slot limit, including the skipped RIOT signature.
 for (bool headered : {false,true}) {
  for (size_t extra : {0,1,2}) {
   stopped=true; erases=writes=finishes=0; flashed.clear();
   usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
   riotboot_hdr_t header={headered?RIOTBOOT_MAGIC:0,0,SLOT0_LEN-RIOTBOOT_HDR_LEN,0};
   usb_setup_t first={sizeof(header)};
   assert(dfu_dnload_handler(nullptr,&dfu,&first)==1);
   packet.resize(sizeof(header)); std::memcpy(packet.data(),&header,sizeof(header));
   assert(dfu_dnload_handler(nullptr,&dfu,&first)==1);
   assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
   assert(dfu.writer.offset==sizeof(header));
   size_t target=SLOT0_LEN-(extra==2?1:0);
   while(dfu.writer.offset<target) {
    size_t count=target-dfu.writer.offset;
    if(count>64) count=64;
    usb_setup_t setup={count};
    assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
    packet.assign(count,0x3c);
    assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
    assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
   }
   assert(dfu.writer.offset==target);
   assert(flashed.size()==target-(headered?4:0));
   if(!extra) {
    usb_setup_t end={0};
    assert(dfu_dnload_handler(nullptr,&dfu,&end)==1);
    assert(finishes==(headered?1:0));
   }
   else {
    int old_writes=writes, old_erases=erases;
    size_t old_size=flashed.size();
    usb_setup_t setup={extra};
    assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
    packet.assign(extra,0x3c);
    assert(dfu_dnload_handler(nullptr,&dfu,&setup)==-1);
    assert(dfu.dfu_state==USB_DFU_STATE_DFU_ERROR);
    assert(dfu.writer.offset==target && flashed.size()==old_size);
    assert(writes==old_writes && erases==old_erases);
   }
  }
 }
 // Declared ROM size is checked in the buffered first transfer, before erasure.
 for (uint32_t payload : {uint32_t(SLOT0_LEN-RIOTBOOT_HDR_LEN),
                          uint32_t(SLOT0_LEN-RIOTBOOT_HDR_LEN+1), UINT32_MAX}) {
  stopped=false; erases=writes=0;
  usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
  riotboot_hdr_t header={RIOTBOOT_MAGIC,0,payload,0};
  usb_setup_t setup={sizeof(header)};
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  packet.resize(sizeof(header)); std::memcpy(packet.data(),&header,sizeof(header));
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1 && erases==0 && writes==0);
  stopped=true;
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  if(payload <= SLOT0_LEN-RIOTBOOT_HDR_LEN) {
   assert(dfu.dfu_state==USB_DFU_STATE_DFU_DL_IDLE && erases==1 && writes==1);
  }
  else {
   assert(dfu.dfu_state==USB_DFU_STATE_DFU_ERROR && erases==0 && writes==0);
  }
 }
 for (size_t short_size : {1,3,4,8,12,15}) {
  stopped=true; erases=writes=0;
  usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
  riotboot_hdr_t header={RIOTBOOT_MAGIC,0,0,0};
  usb_setup_t setup={short_size};
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  packet.assign(reinterpret_cast<uint8_t*>(&header),
                reinterpret_cast<uint8_t*>(&header)+short_size);
  assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
  assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_ERROR && erases==0 && writes==0);
 }
 // Within the slot, finalization accepts lengths that differ from the ROM declaration.
 for (size_t received : {RIOTBOOT_HDR_LEN+63, RIOTBOOT_HDR_LEN+65}) {
  stopped=true; finishes=0; mode_requests=0;
  usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
  riotboot_hdr_t header={RIOTBOOT_MAGIC,0,64,0};
  for (size_t offset=0; offset<received;) {
   size_t count=received-offset < 64 ? received-offset : 64;
   usb_setup_t setup={count};
   assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
   packet.assign(count,0x3c);
   if (offset==0) std::memcpy(packet.data(),&header,sizeof(header));
   assert(dfu_dnload_handler(nullptr,&dfu,&setup)==1);
   assert(dfu_getstatus_handler(nullptr,&dfu,nullptr)==1);
   offset+=count;
  }
  usb_setup_t end={0};
  assert(dfu.writer.offset==received);
  assert(dfu_dnload_handler(nullptr,&dfu,&end)==1);
  assert(dfu.dfu_state==USB_DFU_STATE_DFU_MANIFEST_SYNC && finishes==1 && mode_requests==1);
 }
 usbus_dfu_device_t dfu={USB_DFU_STATE_DFU_IDLE,-1,0,{0}};
 usb_setup_t oversized={513}, empty={0};
 assert(dfu_dnload_handler(nullptr,&dfu,&oversized)==-1);
 assert(dfu_dnload_handler(nullptr,&dfu,&empty)==-1);
 puts("DFU: shared transfer buffer, erase ordering, mode toggles, finalization and slot bounds passed");
}
'''
with tempfile.TemporaryDirectory() as temp:
    test = Path(temp)/'dfu.cpp'
    handlers = ('dfu_dnload_handler', 'dfu_upload_handler',
                'dfu_abort_handler', 'dfu_getstatus_handler')
    test.write_text('\n'.join([mocks, *map(function, handlers), main]))
    exe=Path(temp)/'dfu'
    subprocess.run(['g++','-std=c++20','-Wall','-Wextra','-Werror',str(test),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
