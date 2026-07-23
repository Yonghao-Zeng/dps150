#define __STDC_FORMAT_MACROS 1
#include <inttypes.h>
#include "midas.h"
#include "mfe.h"
#include "odbxx.h"

#include <atomic>
#include <cstring>
#include <string>
#include <thread>

#include <dirent.h>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <sys/time.h>

/*-- DPS150 serial protocol -------------------------------------------*/

#define DPS150_HDR_CMD   0xF1
#define DPS150_HDR_RESP  0xF0
#define DPS150_CMD_GET   0xA1
#define DPS150_CMD_SET   0xB1
#define DPS150_CMD_INIT1 0xC1
#define DPS150_CMD_INIT2 0xB0
#define DPS150_REG_VSET  193
#define DPS150_REG_ISET  194
#define DPS150_REG_VI    195
#define DPS150_REG_OUT   219
#define DPS150_MAX_DEV   4

static std::string detect_default_serial() {
    static const char* prefixes[] = {"ttyACM", "ttyUSB"};
    DIR* d = opendir("/dev");
    if (!d) return "/dev/ttyACM0";
    struct dirent* e;
    std::string found;
    while ((e = readdir(d)) && found.empty()) {
        for (const char* p : prefixes) {
            if (strncmp(e->d_name, p, strlen(p)) == 0) {
                found = std::string("/dev/") + e->d_name;
                break;
            }
        }
    }
    closedir(d);
    return found.empty() ? "/dev/ttyACM0" : found;
}

/*-- DPS150 device wrapper --------------------------------------------*/

class DPS150Device {
  int fd;
  bool connected;
  float v_set, i_set, v_mon, i_mon;
  bool output_on;

  void send_pkt(uint8_t cmd_byte, uint8_t reg, uint8_t* data, uint8_t len) {
    if (fd < 0) return;
    uint8_t csum = reg + len;
    for (uint8_t i = 0; i < len; i++) csum += data[i];
    uint8_t cmd[5 + len];
    cmd[0] = DPS150_HDR_CMD;
    cmd[1] = cmd_byte;
    cmd[2] = reg;
    cmd[3] = len;
    if (len) memcpy(&cmd[4], data, len);
    cmd[4 + len] = csum;
    write(fd, cmd, sizeof(cmd));
    usleep(50000);
  }

  void send_cmd(uint8_t reg, uint8_t* data, uint8_t len) {
    send_pkt(DPS150_CMD_SET, reg, data, len);
  }

  void send_get(uint8_t reg) {
    send_pkt(DPS150_CMD_GET, reg, nullptr, 0);
  }

  int recv_vi(float& v, float& i) {
    if (fd < 0) return -1;
    tcflush(fd, TCIFLUSH);
    send_get(DPS150_REG_VI);
    uint8_t buf[32];
    int n = read(fd, buf, sizeof(buf));
    if (n >= 16 && buf[0] == DPS150_HDR_RESP && buf[1] == DPS150_CMD_GET && buf[2] == DPS150_REG_VI) {
      memcpy(&v, &buf[4], sizeof(float));
      memcpy(&i, &buf[8], sizeof(float));
      return 0;
    }
    return -1;
  }

public:
  DPS150Device() : fd(-1), connected(false), v_set(0), i_set(0), v_mon(0), i_mon(0), output_on(false) {}

  ~DPS150Device() { disconnect(); }

  int connect_device(const char* path) {
    if (connected) return 0;

    fd = open(path, O_RDWR | O_NOCTTY | O_SYNC);
    if (fd < 0) return -1;

    struct termios opts;
    tcgetattr(fd, &opts);
    cfsetispeed(&opts, B115200);
    cfsetospeed(&opts, B115200);
    opts.c_cflag = CS8 | CLOCAL | CREAD;
    opts.c_iflag = IGNPAR;
    opts.c_oflag = 0;
    opts.c_lflag = 0;
    tcflush(fd, TCIFLUSH);
    tcsetattr(fd, TCSANOW, &opts);

    // Init device communication
    uint8_t init_val = 1;
    send_pkt(DPS150_CMD_INIT1, 0, &init_val, 1);
    uint8_t baud_idx = 4;
    send_pkt(DPS150_CMD_INIT2, 0, &baud_idx, 1);

    connected = true;
    return 0;
  }

  void disconnect() {
    if (fd >= 0) {
      send_pkt(DPS150_CMD_INIT1, 0, nullptr, 0);  // disconnect
      close(fd);
      fd = -1;
    }
    connected = false;
  }

  bool is_connected() { return connected; }

  void apply_voltage(float v) {
    v_set = v;
    float data = v;
    uint8_t buf[4];
    memcpy(buf, &data, sizeof(float));
    send_cmd(DPS150_REG_VSET, buf, 4);
  }

  void apply_current(float i) {
    i_set = i;
    float data = i;
    uint8_t buf[4];
    memcpy(buf, &data, sizeof(float));
    send_cmd(DPS150_REG_ISET, buf, 4);
  }

  void apply_output(bool on) {
    output_on = on;
    uint8_t val = on ? 1 : 0;
    send_cmd(DPS150_REG_OUT, &val, 1);
  }

  void read_status(float& v, float& i) {
    if (recv_vi(v_mon, i_mon) == 0) {
      tcflush(fd, TCIFLUSH);
    }
    v = v_mon;
    i = i_mon;
  }

  float get_v_mon() { return v_mon; }
  float get_i_mon() { return i_mon; }
  float get_v_set() { return v_set; }
  float get_i_set() { return i_set; }
  bool  get_output() { return output_on; }
};

/*-- Globals ----------------------------------------------------------*/

const char* frontend_name = "DPS150";
const char* frontend_file_name = __FILE__;

BOOL frontend_call_loop = FALSE;
INT  display_period = 0;

INT  max_event_size      = 1024 * 1024;
INT  max_event_size_frag = 1024 * 1024;
INT  event_buffer_size   = 10 * 1024 * 1024;

DPS150Device dev[DPS150_MAX_DEV];
midas::odb   settings;
midas::odb   hist_vars;
int          num_devices = 1;
extern HNDLE hDB;

// Cached state for change detection across poll cycles
static char  last_serial[DPS150_MAX_DEV][256] = {{0}};
static float last_vset[DPS150_MAX_DEV]  = {-1};
static float last_iset[DPS150_MAX_DEV]  = {-1};
static int   last_output[DPS150_MAX_DEV] = {-1};  // -1 = uninit, 0=off, 1=on
static bool  device_initialized[DPS150_MAX_DEV] = {false};

/*-- Function declarations --------------------------------------------*/

INT frontend_init(void);
INT frontend_exit(void);
INT begin_of_run(INT, char*);
INT end_of_run(INT, char*);
INT pause_run(INT, char*);
INT resume_run(INT, char*);
INT frontend_loop(void);
INT read_periodic_event(char* pevent, INT off);
INT poll_event(INT, INT, BOOL);
INT interrupt_configure(INT, INT, POINTER_T);

BOOL equipment_common_overwrite = TRUE;

EQUIPMENT equipment[] = {
  {"DPS150%02d",             // equipment name
   {1002, 0,                 // event ID, trigger mask
    "SYSTEM",                // event buffer
    EQ_PERIODIC,             // equipment type
    0,                       // event source
    "MIDAS",                 // format
    TRUE,                    // enabled
    RO_ALWAYS,               // always read
    2000,                    // poll every 2000 ms
    0,                       // event limit
    0,                       // num sub events
    1,                       // log history
    "", "", "", "", "", 0},
   read_periodic_event       // readout routine
  },
  {""}
};

/*-- Frontend Init ----------------------------------------------------*/

INT frontend_init() {
  cm_get_experiment_database(&hDB, NULL);

  // Create ODB settings structure (no ConnectDevices/ApplySettings —
  // settings are applied automatically on every poll cycle)
  char settings_path[256];
  snprintf(settings_path, sizeof(settings_path), "/Equipment/%s/Settings", equipment[0].name);
  midas::odb default_settings = {
    {"Devices", {}},
  };
  default_settings.connect_and_fix_structure(settings_path);
  settings.connect(settings_path);

  // Create Device0 with defaults
  {
    char bpath[256];
    snprintf(bpath, sizeof(bpath), "%s/Devices/Device0", settings_path);
    midas::odb defaults({
      {"Vset (V)",   0.0f},
      {"Iset (A)",   0.0f},
      {"Output",     false},
      {"Vmon (V)",   0.0f},
      {"Imon (A)",   0.0f},
    });
    defaults.connect_and_fix_structure(bpath);

    // Set string keys directly (odbxx mis-parses values starting with "/")
    midas::odb dev0;
    dev0.connect(bpath);
    dev0["SerialPort"] = detect_default_serial();
    dev0["Status"] = std::string("Not connected");
  }

  // Discover additional devices (1..DPS150_MAX_DEV-1)
  num_devices = 1;
  for (int i = 1; i < DPS150_MAX_DEV; i++) {
    char bpath[256];
    snprintf(bpath, sizeof(bpath), "%s/Devices/Device%d", settings_path, i);
    HNDLE hKey;
    if (db_find_key(hDB, 0, bpath, &hKey) == DB_SUCCESS) {
      num_devices = i + 1;
    } else {
      break;
    }
  }

  cm_msg(MINFO, "DPS150", "Found %d device(s) in ODB", num_devices);

  // Create history Variables subtree
  {
    char var_path[256];
    snprintf(var_path, sizeof(var_path), "/Equipment/%s/Variables", equipment[0].name);
    hist_vars.connect(var_path, true);

    for (int i = 0; i < num_devices; i++) {
      char vname[64];
      snprintf(vname, sizeof(vname), "Vmon_B%d", i);
      hist_vars[vname] = 0.0f;
      snprintf(vname, sizeof(vname), "Imon_B%d", i);
      hist_vars[vname] = 0.0f;
      snprintf(vname, sizeof(vname), "Vset_B%d", i);
      hist_vars[vname] = 0.0f;
      snprintf(vname, sizeof(vname), "Iset_B%d", i);
      hist_vars[vname] = 0.0f;
      snprintf(vname, sizeof(vname), "Output_B%d", i);
      hist_vars[vname] = 0.0f;
    }
    cm_msg(MINFO, "DPS150", "Created 5 history variables per device under %s", var_path);
  }

  return SUCCESS;
}

INT frontend_exit() {
  for (int i = 0; i < DPS150_MAX_DEV; i++)
    dev[i].disconnect();
  return SUCCESS;
}

INT begin_of_run(INT run_number, char* error) {
  // Auto-connect any unconnected devices at run start
  return SUCCESS;
}

INT end_of_run(INT run_number, char* error) {
  return SUCCESS;
}

INT pause_run(INT run_number, char* error) {
  return SUCCESS;
}

INT resume_run(INT run_number, char* error) {
  return SUCCESS;
}

INT frontend_loop() {
  return SUCCESS;
}

INT poll_event(INT source, INT count, BOOL test) {
  if (test) ss_sleep(count);
  return TRUE;  // Periodic equipment always ready
}

INT interrupt_configure(INT cmd, INT source, POINTER_T adr) {
  return SUCCESS;
}

/*-- Periodic readout (auto-connect, apply settings, monitor, history) --*/

INT read_periodic_event(char* pevent, INT off) {
  bk_init32(pevent);
  char status_buf[256];

  for (int i = 0; i < num_devices && i < DPS150_MAX_DEV; i++) {
    char bpath[256];
    snprintf(bpath, sizeof(bpath), "/Equipment/%s/Settings/Devices/Device%d", equipment[0].name, i);

    midas::odb dev_odb;
    try { dev_odb.connect(bpath); }
    catch (...) { continue; }

    // --- 1. Read current settings from ODB ---
    std::string serial;
    float vset = 0, iset = 0;
    bool  output_on = false;
    try {
      serial = (std::string)dev_odb["SerialPort"];
      vset   = dev_odb["Vset (V)"];
      iset   = dev_odb["Iset (A)"];
      output_on = (BOOL)dev_odb["Output"];
    } catch (...) { continue; }

    // --- 2. Connect / reconnect if SerialPort changed ---
    if (!device_initialized[i] || strcmp(last_serial[i], serial.c_str()) != 0) {
      dev[i].disconnect();
      strncpy(last_serial[i], serial.c_str(), sizeof(last_serial[i]) - 1);

      if (!serial.empty() && serial[0] == '/') {
        int ret = dev[i].connect_device(serial.c_str());
        if (ret == 0) {
          cm_msg(MINFO, "DPS150", "Device %d: connected to %s", i, serial.c_str());
        } else {
          cm_msg(MERROR, "DPS150", "Device %d: failed to open %s", i, serial.c_str());
        }
      }
      // Reset cached values to force re-apply after (re)connect
      last_vset[i]   = -1;
      last_iset[i]   = -1;
      last_output[i] = -1;
      device_initialized[i] = true;
    }

    // --- 3. Apply settings if connected ---
    if (dev[i].is_connected()) {
      if (vset != last_vset[i]) {
        dev[i].apply_voltage(vset);
        last_vset[i] = vset;
      }
      if (iset != last_iset[i]) {
        dev[i].apply_current(iset);
        last_iset[i] = iset;
      }
      int out_val = output_on ? 1 : 0;
      if (out_val != last_output[i]) {
        dev[i].apply_output(output_on);
        last_output[i] = out_val;
        cm_msg(MINFO, "DPS150", "Device %d: output %s", i, output_on ? "ON" : "OFF");
      }
    }

    // --- 4. Read back V/I from hardware ---
    float vmon = 0, imon = 0;
    if (dev[i].is_connected()) {
      dev[i].read_status(vmon, imon);
      dev_odb["Vmon (V)"] = vmon;
      dev_odb["Imon (A)"] = imon;
    }

    // --- 5. Update Status string ---
    if (!dev[i].is_connected()) {
      snprintf(status_buf, sizeof(status_buf), "Not connected");
    } else if (dev[i].get_output()) {
      snprintf(status_buf, sizeof(status_buf), "ON | %.1fV %.2fA", vmon, imon);
    } else {
      snprintf(status_buf, sizeof(status_buf), "OFF | %.1fV %.2fA", vmon, imon);
    }
    dev_odb["Status"].set_string_size(status_buf, 64);

    // --- 6. Update history Variables ---
    float out_float = dev[i].get_output() ? 1.0f : 0.0f;
    char vname[64];
    try {
      snprintf(vname, sizeof(vname), "Vmon_B%d", i);
      hist_vars[vname] = vmon;
      snprintf(vname, sizeof(vname), "Imon_B%d", i);
      hist_vars[vname] = imon;
      snprintf(vname, sizeof(vname), "Vset_B%d", i);
      hist_vars[vname] = vset;
      snprintf(vname, sizeof(vname), "Iset_B%d", i);
      hist_vars[vname] = iset;
      snprintf(vname, sizeof(vname), "Output_B%d", i);
      hist_vars[vname] = out_float;
    } catch (...) {}

    // --- 7. Write event bank for MIDAS history logging ---
    float data[5] = {vmon, imon, vset, iset, out_float};
    char bank_name[8];
    snprintf(bank_name, sizeof(bank_name), "VAR%d", i);

    float* pdata;
    bk_create(pevent, bank_name, TID_FLOAT, (void**)&pdata);
    memcpy(pdata, data, sizeof(data));
    bk_close(pevent, pdata + 5);
  }

  return bk_size(pevent);
}
