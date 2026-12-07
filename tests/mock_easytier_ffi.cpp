// Mock easytier-ffi for the host unit test of et_dataplane.cpp.
// It implements the data-plane ABI v3 surface with an in-process queue, enough
// to exercise bind/send/recv/completion handling without a real EasyTier.
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

extern "C" {

typedef struct {
    uint16_t family;
    uint16_t port;
    uint8_t addr[16];
} DataPlaneSocketAddr;

typedef struct {
    uint64_t operation_id;
    uint16_t operation_kind;
    uint16_t status;
} DataPlaneCompletion;

typedef struct {
    const char *key;
    const char *value;
} KeyValuePair;

struct Op {
    uint64_t id;
    uint16_t kind;
    uint16_t status = 0;
    std::vector<uint8_t> data;
    DataPlaneSocketAddr from{};
    uint64_t resource = 0;
};

static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::deque<Op> g_done;
static std::vector<Op> g_pending;
static uint64_t g_next_op = 1;
static uint64_t g_next_res = 1;
static std::vector<uint8_t> g_last_packet;
static DataPlaneSocketAddr g_last_from;
static bool g_have_packet = false;
static uint64_t g_session = 0;

static Op *find_pending(uint64_t id) {
    for (auto &op : g_pending)
        if (op.id == id)
            return &op;
    return nullptr;
}

static void complete(Op op) {
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_done.push_back(std::move(op));
    }
    g_cv.notify_all();
}

int parse_config(const char *) { return 0; }

int run_network_instance(const char *) { return 0; }

int retain_network_instance(const char *const *, size_t) { return 0; }

int collect_network_infos(KeyValuePair *infos, size_t max_length) {
    if (max_length == 0)
        return 0;
    static const char key[] = "ss-delta";
    static std::string json = "{\"virtual_ipv4\":{\"address\":{\"addr\":3323068417},\"network_length\":16},"
                              "\"peers\":[{\"ipv4_addr\":{\"address\":{\"addr\":3323068418},\"network_length\":16}}]}";
    infos[0].key = key;
    infos[0].value = json.c_str();
    return 1;
}

void get_error_msg(const char **msg) { *msg = nullptr; }
void free_string(const char *) {}

int data_plane_session_open(const char *, uint64_t *session) {
    g_session = 1;
    *session = 1;
    return 0;
}

int data_plane_session_close(uint64_t) {
    g_session = 0;
    return 0;
}

int data_plane_tcp_connect_submit(uint64_t, DataPlaneSocketAddr, uint64_t, uint64_t *) { return -12; }
int data_plane_tcp_bind_submit(uint64_t, uint16_t, uint64_t, uint64_t *) { return -12; }
int data_plane_tcp_accept_submit(uint64_t, uint64_t, uint64_t, uint64_t *) { return -12; }
int data_plane_tcp_read_submit(uint64_t, uint64_t, uint32_t, uint64_t *) { return -12; }
int data_plane_tcp_write_submit(uint64_t, uint64_t, const uint8_t *, uint32_t, uint64_t *) { return -12; }

int data_plane_tcp_connect_result_take(uint64_t, uint64_t, uint64_t *, DataPlaneSocketAddr *, DataPlaneSocketAddr *) { return -12; }
int data_plane_tcp_bind_result_take(uint64_t, uint64_t, uint64_t *, DataPlaneSocketAddr *) { return -12; }
int data_plane_tcp_accept_result_take(uint64_t, uint64_t, uint64_t *, DataPlaneSocketAddr *, DataPlaneSocketAddr *) { return -12; }
int data_plane_tcp_read_result_take(uint64_t, uint64_t, uint8_t *, uint32_t, uint32_t *, bool *) { return -12; }
int data_plane_tcp_write_result_take(uint64_t, uint64_t, uint32_t *) { return -12; }

int data_plane_udp_bind_submit(uint64_t, uint16_t port, uint64_t, uint64_t *op_id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    Op op;
    op.id = g_next_op++;
    op.kind = 6;
    op.resource = g_next_res++;
    *op_id = op.id;
    g_pending.push_back(op);
    return 0;
}

int data_plane_udp_receive_submit(uint64_t, uint64_t resource, uint32_t cap, uint64_t *op_id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    Op op;
    op.id = g_next_op++;
    op.kind = 7;
    op.resource = resource;
    *op_id = op.id;
    g_pending.push_back(op);
    return 0;
}

int data_plane_udp_send_submit(uint64_t, uint64_t resource, DataPlaneSocketAddr to, const uint8_t *data, uint32_t len, uint64_t *op_id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    Op op;
    op.id = g_next_op++;
    op.kind = 8;
    op.resource = resource;
    op.data.assign(data, data + len);
    op.from = to;
    g_last_packet.assign(data, data + len);
    g_last_from = to;
    g_have_packet = true;
    *op_id = op.id;
    g_pending.push_back(op);
    return 0;
}

int data_plane_resource_deadline_set(uint64_t, uint64_t, uint32_t, uint64_t) { return 0; }
int data_plane_operation_cancel(uint64_t, uint64_t) { return 0; }

int data_plane_operation_free(uint64_t, uint64_t op_id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    for (auto it = g_pending.begin(); it != g_pending.end(); ++it) {
        if (it->id == op_id) {
            g_pending.erase(it);
            return 0;
        }
    }
    return 0;
}

int data_plane_resource_close(uint64_t, uint64_t) { return 0; }

int data_plane_completion_wait(uint64_t, uint64_t timeout_ms) {
    std::unique_lock<std::mutex> lk(g_mtx);
    if (!g_done.empty())
        return 1;
    // Complete pending sends immediately; a receive completes with the last
    // sent packet (the test's loopback).
    std::vector<Op> ready;
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        if (it->kind == 6) {
            ready.push_back(*it);
            it = g_pending.erase(it);
        } else if (it->kind == 8) {
            ready.push_back(*it);
            it = g_pending.erase(it);
        } else if (it->kind == 7 && g_have_packet) {
            it->data = g_last_packet;
            it->from = g_last_from;
            ready.push_back(*it);
            it = g_pending.erase(it);
        } else {
            ++it;
        }
    }
    for (auto &op : ready)
        g_done.push_back(std::move(op));
    if (!g_done.empty())
        return 1;
    g_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms));
    return g_done.empty() ? 0 : 1;
}

int data_plane_completion_drain(uint64_t, DataPlaneCompletion *out, uint32_t max) {
    std::lock_guard<std::mutex> lk(g_mtx);
    uint32_t n = 0;
    while (!g_done.empty() && n < max) {
        out[n].operation_id = g_done.front().id;
        out[n].operation_kind = g_done.front().kind;
        out[n].status = g_done.front().status;
        g_done.pop_front();
        n++;
    }
    return (int)n;
}

int data_plane_udp_bind_result_take(uint64_t, uint64_t op_id, uint64_t *resource, DataPlaneSocketAddr *local) {
    std::lock_guard<std::mutex> lk(g_mtx);
    // The completion was drained and its result moved out; find it in a side map.
    // For the test, the bind resource is the next id; report it.
    static uint64_t last_bind = 0;
    if (!last_bind)
        last_bind = 1;
    *resource = last_bind++;
    if (local) {
        std::memset(local, 0, sizeof(*local));
        local->family = 4;
        local->port = 36991;
        local->addr[0] = 198;
        local->addr[1] = 18;
        local->addr[2] = 0;
        local->addr[3] = 1;
    }
    return 0;
}

int data_plane_udp_receive_result_take(uint64_t, uint64_t op_id, uint8_t *buf, uint32_t cap, uint32_t *len, DataPlaneSocketAddr *from, bool *truncated) {
    std::lock_guard<std::mutex> lk(g_mtx);
    const uint32_t n = (uint32_t)std::min<size_t>(g_last_packet.size(), cap);
    std::memcpy(buf, g_last_packet.data(), n);
    *len = n;
    *from = g_last_from;
    *truncated = false;
    return 0;
}

int data_plane_udp_send_result_take(uint64_t, uint64_t op_id, uint32_t *sent) {
    std::lock_guard<std::mutex> lk(g_mtx);
    *sent = (uint32_t)g_last_packet.size();
    return 0;
}

} // extern "C"
