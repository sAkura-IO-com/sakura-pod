#include "core/api/pod_bt.h"
#include "core/net/net_infra.h"
#include <string.h>

bool pod_bt_auto_enable_on_page(void) { return NET_AUTO_ENABLE_ON_PAGE != 0; }

esp_err_t pod_bt_set(bool on) { return net_infra_bt_set(on); }
esp_err_t pod_bt_scan_start(void) { return net_infra_bt_scan_start(); }
esp_err_t pod_bt_scan_stop(void) { return net_infra_bt_scan_stop(); }
int pod_bt_scan_count(void) { return net_infra_bt_scan_count(); }
int pod_bt_bond_count(void) { return net_infra_bt_bond_count(); }
esp_err_t pod_bt_connect(const uint8_t bda[6]) { return net_infra_bt_connect(bda); }
esp_err_t pod_bt_disconnect(void) { return net_infra_bt_disconnect(); }
esp_err_t pod_bt_forget(const uint8_t bda[6]) { return net_infra_bt_forget(bda); }
esp_err_t pod_bt_set_name(const char *name) { return net_infra_bt_set_name(name); }
esp_err_t pod_bt_set_discoverable(bool on) { return net_infra_bt_set_discoverable(on); }

void pod_bt_get_status(pod_bt_status_t *out)
{
    if (!out) return;
    net_status_t s;
    net_infra_get_status(&s);
    memset(out, 0, sizeof(*out));
    out->on = s.bt_on;
    out->active = s.bt_active;
    out->scanning = s.bt_scanning;
    out->discoverable = s.bt_discoverable;
    memcpy(out->name, s.bt_name, sizeof(out->name));
    memcpy(out->mac, s.bt_mac, sizeof(out->mac));
    out->connecting = s.bt_connecting;
    out->connected = s.bt_connected;
    out->configured = s.bt_configured;
    out->streaming = s.bt_streaming;
    out->absolute_volume = s.bt_absolute_volume;
    memcpy(out->peer_bda, s.bt_peer_bda, sizeof(out->peer_bda));
    memcpy(out->peer_name, s.bt_peer_name, sizeof(out->peer_name));
    out->last_error = s.bt_last_error;
    out->scan_paused = (pod_bt_scan_pause_t)s.bt_scan_paused;
    out->scan_revision = s.bt_scan_revision;
    out->bond_revision = s.bt_bond_revision;
    out->generation = s.bt_generation;
    out->sample_rate = s.bt_sample_rate;
    out->channels = s.bt_channels;
}

static void copy_device(pod_bt_device_t *out, const net_bt_device_t *in)
{
    memcpy(out->bda, in->bda, sizeof(out->bda));
    memcpy(out->name, in->name, sizeof(out->name));
    out->rssi = in->rssi;
    out->bonded = in->bonded;
}

bool pod_bt_scan_get(int idx, pod_bt_device_t *out)
{
    net_bt_device_t d;
    if (!out || !net_infra_bt_scan_get(idx, &d)) return false;
    copy_device(out, &d);
    return true;
}

bool pod_bt_bond_get(int idx, pod_bt_device_t *out)
{
    net_bt_device_t d;
    if (!out || !net_infra_bt_bond_get(idx, &d)) return false;
    copy_device(out, &d);
    return true;
}
