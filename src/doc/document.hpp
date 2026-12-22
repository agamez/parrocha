// Document: xref (table, stream, hybrid, /Prev chains, repair scan), lazy objects, object streams,
// page lookup without recursion.
#pragma once
#include <atomic>
#include <cstdlib>
#include <deque>
#include <list>
#include <unordered_set>
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "../filter/inflate.hpp"
#include "../syntax/lexer.hpp"

namespace parrocha {

struct FilterSpec {
    u32 name = 0;  // filter name id (n_FlateDecode, ...)
    int predictor = 1, colors = 1, bpc = 8, columns = 1, early = 1;
    // CCITTFaxDecode / DCTDecode parameters.
    int k = 0, ccols = 1728, rows = 0, color_transform = -1;
    bool black_is_1 = false, byte_align = false, eob = true, eol = false;
};

// Decodes `raw` through the filter chain. Pure: safe to call from any thread.
Result<std::vector<u8>> decode_filters(Bytes raw, const std::vector<FilterSpec> &specs, u64 max_out, bool partial = false,
                                      std::vector<u8> *reuse = nullptr);  // reuse: see inflate()

struct XEntry {  // 8 bytes: one per object (4 M objects in the infinito)
    u64 type : 2 = 0;   // 0 free/unknown, 1 in file at `off`, 2 in object stream `off` at index `idx`
    u64 idx : 24 = 0;   // larger indexes are stored as the max: a lying index falls back to a search by number
    u64 off : 38 = 0;   // byte offset (files up to 256 GB) or object stream number
    XEntry() = default;
    XEntry(u8 t, u16 /*gen: never read*/, u32 i, u64 o) {
        if (o >> 38) t = 0, o = 0;
        type = t; idx = std::min<u32>(i, (1u << 24) - 1); off = o;
    }
};

struct PageInfo {
    Obj page;            // the /Page dictionary
    double box[4] = {0, 0, 612, 792};  // MediaBox (or CropBox ∩ MediaBox), in default user space
    int rotate = 0;      // 0, 90, 180, 270
    double user_unit = 1;
    Obj resources;       // inherited /Resources (may be null)
    // Size in points after UserUnit and rotation.
    double width_pt() const { return (rotate % 180 ? box[3] - box[1] : box[2] - box[0]) * user_unit; }
    double height_pt() const { return (rotate % 180 ? box[2] - box[0] : box[3] - box[1]) * user_unit; }
};

struct NodeInfo {
    Obj obj;                 // reference (or direct dict)
    bool has_kids = false, typed_page = false, typed_pages = false, invalid = false;
    i64 count = -1;
    u8 has_attr = 0;         // bit 0 MediaBox, 1 CropBox, 2 Rotate, 3 Resources
    std::vector<Obj> kids;
    void reset() {  // keeps the kids buffer's capacity
        obj = Obj::null();
        has_kids = typed_page = typed_pages = invalid = false;
        count = -1;
        has_attr = 0;
        kids.clear();
    }
};

struct TreeRec {
    enum : u8 { Known = 1, HasKids = 2, TypedPage = 4 };
    u8 flags = 0;
    u8 attrs = 0;
    u8 pool = 0;        // which kid pool (index worker) holds the kids
    u32 nkids = 0;
    i32 count = -1;     // clamped to INT32_MAX (a page tree that large cannot be held anyway)
    u32 kids_off = 0;   // within its pool
};  // 16 bytes: one per object, so 4 M objects cost 64 MB

class Document {
public:
    static Result<std::unique_ptr<Document>> open(const char *path, const Budget &budget = {});

    Store &store() { return st_; }
    Bytes file() const { return file_.bytes(); }

    // Resolve indirect references (bounded chain).
    Result<Obj> resolve(const Obj &o);
    Result<Obj> load(i64 num);
    // Dictionary lookup that resolves the dict and the value.
    Result<Obj> get(const Obj &dict, u32 key);

    // Decoded stream data (all filters we support). `max_out` caps the decoded size.
    // partial: a stream longer than max_out returns its first max_out bytes instead of failing.
    Result<std::vector<u8>> stream_data(const Obj &stream, u64 max_out = 0, bool partial = false);
    Result<std::vector<FilterSpec>> filter_specs(const Obj &stream);
    // stream_data for streams that are run repeatedly (form XObjects drawn on every page): decoded once per
    // document and kept while they fit a byte budget. Null on a decoding error.
    std::shared_ptr<const std::vector<u8>> stream_data_shared(const Obj &stream);

    // Large decoded-content cache (PARROCHA_INFLATECACHE=1; default off keeps all behavior unchanged).
    // Entries are either decoded streams or a page's concatenated content (owned by the content interpreter),
    // kept across draws up to a total budget (default 1024 MiB, PARROCHA_INFLATECACHE_MB overrides). Evicts the
    // oldest entries when the budget would be exceeded; an entry larger than the budget is not cached.
    struct DecodedBuf {
        std::shared_ptr<const std::vector<u8>> vec;  // set for vector-backed entries (stream_data_shared)
        std::shared_ptr<const void> owner;           // keeps p alive (vector or anonymous mapping)
        const u8 *p = nullptr;
        size_t n = 0;
        Bytes bytes() const { return {p, n}; }
    };
    static bool inflate_cache_enabled();
    std::shared_ptr<const DecodedBuf> decoded_cache_get(u64 key);
    void decoded_cache_put(u64 key, std::shared_ptr<const DecodedBuf> buf);

    // Retained per-page render plans (opaque, owned by the content interpreter; PARROCHA_RETAIN=1).
    // Document-wide LRU cache: total bytes capped by PARROCHA_PLAN_MB (default 2048 MiB); the per-plan byte
    // admission cap (PARROCHA_RETAIN_MB) is enforced by the interpreter before calling set_page_plan.
    std::shared_ptr<void> page_plan(u64 key);
    void set_page_plan(u64 key, std::shared_ptr<void> plan, size_t bytes = 0);
    void touch_page_plan(u64 key);
    size_t plan_cache_bytes();
    u64 plan_eviction_count();
    size_t plan_page_count();
    bool plan_known_unretainable(u64 key);
    void set_plan_unretainable(u64 key, bool v);

    const Obj &root() const { return root_; }
    i64 page_count() const { return page_count_; }
    Result<PageInfo> page(i64 index);  // 0-based

    // Statistics for the adapter / debugging.
    bool repaired() const { return repaired_; }
    size_t xref_size() const { return xref_.size(); }

private:
    Document() = default;
    Result<bool> read_xref_chain();
    Result<u64> read_xref_section(u64 off, Obj *trailer);  // returns 0 or /XRefStm handled inside
    Result<bool> read_xref_stream(u64 off, Obj *trailer);
    Result<bool> repair();
    Result<Obj> parse_indirect_at(u64 off, i64 expect_num);
    Result<Obj> load_from_objstm(u64 stm_num, u32 idx, i64 num);
    void set_entry(i64 num, const XEntry &e);
    Result<bool> init_pages();
    Result<Bytes> object_bytes(i64 num, size_t *pos);
    bool peek_node(i64 num, NodeInfo *ni);
    Result<bool> node_info(const Obj &ref, NodeInfo *ni);
    Result<bool> build_tree_index();
    // Second, lazy phase of the index: page-tree dicts stored as plain in-file objects (not in object streams).
    // Run when the walk keeps meeting unindexed nodes; most deep trees live entirely in object streams.
    void scan_infile_tree();
    bool tree_infile_done_ = false;
    u64 slow_since_index_ = 0;
    unsigned tree_workers_ = 1;
    // Chain-shaped page trees (each node: one page, then the next node). A node's depth there is
    // page_count − /Count, so index records place themselves (depth → object number + 1) without a traversal;
    // chain_validate() then checks every link in parallel, and page() jumps straight to the target depth.
    std::unique_ptr<std::atomic<u32>[]> chain_slot_;
    i64 chain_n_ = 0;        // slots allocated (page_count_ when the index was built)
    int chain_state_ = 0;    // 0 not validated, 1 valid, -1 not a chain
    i64 chain_end_ = 0;      // depth of the last node (all its kids are pages)
    std::vector<u8> chain_attrs_;  // inheritable attributes defined at each depth
    void chain_place(i64 num, const NodeInfo &ni) {
        if (chain_slot_ && ni.has_kids && !ni.typed_page && ni.count >= 1 && ni.count <= chain_n_ && u64(num) < UINT32_MAX)
            chain_slot_[size_t(chain_n_ - ni.count)].store(u32(num + 1), std::memory_order_relaxed);
    }
    bool chain_validate();
    LazyTable<TreeRec> tree_;
    const bool getenv_noslowwalk_ = getenv("PARROCHA_NOFASTWALK") != nullptr;
    std::vector<std::vector<Obj>> tree_kid_pools_;
    bool tree_index_ready_ = false;
    u64 slow_nodes_ = 0;
    // With `visit`, each decoded stream is handed to visit(worker, stream number, stream) on its worker and then
    // dropped (not cached): the tree index reads them once, and keeping 4 M objects' bytes costs ~1 GB.
    struct ObjStm;
    Result<bool> decode_all_objstms(const std::function<void(unsigned, u64, const ObjStm &)> *visit = nullptr, unsigned *nworkers = nullptr);

    MappedFile file_;
    Store st_;
    Budget budget_;
    LazyTable<XEntry> xref_;
    LazyTable<Obj> cache_;
    LazyTable<u8> state_;  // 0 not loaded, 1 loading (cycle guard), 2 loaded
    struct ObjStm {
        std::vector<u8> data;
        std::vector<std::pair<i64, u64>> offsets;  // (num, offset from /First)
        u64 first = 0;
        bool ok = false;
    };
    std::unordered_map<u64, std::unique_ptr<ObjStm>> objstms_;
    bool bulk_decoded_ = false;
    std::mutex shared_mu_;
    std::unordered_map<u64, std::shared_ptr<const std::vector<u8>>> shared_streams_;  // by data offset
    size_t shared_bytes_ = 0;
    std::mutex decoded_mu_;
    struct DecodedEntry {
        std::shared_ptr<const DecodedBuf> buf;
        std::list<u64>::iterator lru;
    };
    std::unordered_map<u64, DecodedEntry> decoded_;
    std::list<u64> decoded_order_;  // front = least recently used (evicted first), back = most recent
    size_t decoded_bytes_ = 0;
    std::mutex plan_mu_;
    struct PlanEntry {
        std::shared_ptr<void> plan;
        size_t bytes = 0;
        std::list<u64>::iterator lru;
    };
    std::unordered_map<u64, PlanEntry> page_plans_;
    std::list<u64> plan_lru_;  // front = most recently recorded/replayed
    size_t plan_bytes_ = 0;
    u64 plan_evictions_ = 0;
    std::unordered_set<u64> plan_unretainable_;
    Obj trailer_;
    Obj root_, pages_root_;
    i64 page_count_ = 0;
    bool repaired_ = false;
};

}  // namespace parrocha
