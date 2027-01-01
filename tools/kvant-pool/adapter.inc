// ABI adapter for the optional native Kvant matrix kernels.
// The Rust pool owns worker creation, scheduling and teardown.
extern "C" {
    struct OsKvantPool;
    OsKvantPool* os_kv_create(uint32_t, void(*)(void*, uint32_t, uint32_t));
    void os_kv_run(OsKvantPool*, void*);
    void os_kv_destroy(OsKvantPool*);
}

struct KvBatch {
    const QMat& m;
    const float* x;
    const int8_t* xq;
    float xsc;
    float* y;
};

extern "C" void os_kv_rows(void* opaque, uint32_t lane, uint32_t count) {
    const auto& job = *static_cast<const KvBatch*>(opaque);
    const auto& m = job.m;
    const int cols = m.cols;
    const int chunk = (m.rows + int(count) - 1) / int(count);
    const int start = int(lane) * chunk;
    const int end = std::min(m.rows, start + chunk);
    if (g_qact) {
        for (int r = start; r < end; r++)
            job.y[r] = dot_i8_i8(m.q + (size_t)r * cols, job.xq, cols) * (m.scale[r] * job.xsc);
    } else {
        for (int r = start; r < end; r++)
            job.y[r] = dot_i8_f32(m.q + (size_t)r * cols, job.x, cols) * m.scale[r];
    }
}

struct Pool {
    OsKvantPool* state = nullptr;
    void init(int nt) { shutdown(); state = os_kv_create(uint32_t(nt), os_kv_rows); }
    void run(const QMat& m, const float* x, const int8_t* xq, float xsc, float* y) {
        KvBatch batch{m, x, xq, xsc, y};
        os_kv_run(state, &batch);
    }
    void shutdown() { os_kv_destroy(state); state = nullptr; }
    ~Pool() { shutdown(); }
};
