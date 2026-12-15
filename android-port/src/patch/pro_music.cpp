// See pro_music.h. CPK = 16-byte packets ("CPK ", "TOC ", "ETOC") each holding a CRI @UTF table (big-endian):
// header 24 bytes, column schema (flags byte + name, constant values inline), fixed-width rows, string pool, data
// pool. The output keeps the base archive's header and TOC schema; entries are stored uncompressed and aligned.
#include "patch/pro_music.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace patch {
namespace {

enum : uint8_t { T_U8, T_S8, T_U16, T_S16, T_U32, T_S32, T_U64, T_S64, T_F32, T_F64, T_STR, T_DATA };
enum : uint8_t { ZERO = 0x10, CONST = 0x30, PERROW = 0x50, CONST2 = 0x70 };
constexpr uint8_t kSizes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4, 8};

[[noreturn]] void fail(const std::string& m) { throw std::runtime_error(m); }

uint64_t be(const uint8_t* p, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; i++) v = v << 8 | p[i];
  return v;
}
void put_be(std::vector<uint8_t>& o, uint64_t v, int n) {
  for (int i = n - 1; i >= 0; i--) o.push_back(uint8_t(v >> (8 * i)));
}

struct Val {
  uint64_t u = 0;  // integers and floats (raw bits)
  std::string s;
  std::vector<uint8_t> d;
};
struct Col {
  std::string name;
  uint8_t flags;
  Val konst;
};
struct Utf {
  std::string name;
  std::vector<Col> cols;
  std::vector<std::map<std::string, Val>> rows;

  uint64_t& u(size_t r, const char* c) { return rows[r][c].u; }
};

void deobfuscate(std::vector<uint8_t>& b) {
  uint8_t m = 0x5f;
  for (uint8_t& c : b) c ^= m, m = uint8_t(m * 0x15);
}

Utf parse_utf(std::vector<uint8_t> b) {
  if (b.size() < 8) fail("table too short");
  if (std::memcmp(b.data(), "@UTF", 4) != 0) {
    deobfuscate(b);
    if (std::memcmp(b.data(), "@UTF", 4) != 0) fail("bad @UTF table");
  }
  uint32_t size = uint32_t(be(&b[4], 4));
  if (size < 24 || b.size() - 8 < size) fail("truncated @UTF table");
  const uint8_t* t = b.data() + 8;
  uint32_t rows_off = uint32_t(be(t + 2, 2)), strings_off = uint32_t(be(t + 4, 4)), data_off = uint32_t(be(t + 8, 4));
  uint32_t name_off = uint32_t(be(t + 12, 4)), ncols = uint32_t(be(t + 16, 2)), row_len = uint32_t(be(t + 18, 2));
  uint32_t nrows = uint32_t(be(t + 20, 4));
  if (strings_off > size || data_off > size || rows_off + uint64_t(row_len) * nrows > size) fail("bad @UTF layout");
  auto str = [&](uint32_t off) {
    size_t a = size_t(strings_off) + off;
    if (a >= size) fail("bad @UTF string");
    return std::string(reinterpret_cast<const char*>(t + a), strnlen(reinterpret_cast<const char*>(t + a), size - a));
  };
  auto val = [&](uint8_t typ, size_t pos) {
    Val v;
    if (pos + kSizes[typ] > size) fail("bad @UTF value");
    if (typ == T_STR) v.s = str(uint32_t(be(t + pos, 4)));
    else if (typ == T_DATA) {
      uint32_t o = uint32_t(be(t + pos, 4)), n = uint32_t(be(t + pos + 4, 4));
      if (uint64_t(data_off) + o + n > size) fail("bad @UTF data");
      v.d.assign(t + data_off + o, t + data_off + o + n);
    } else v.u = be(t + pos, kSizes[typ]);
    return v;
  };
  Utf u;
  u.name = str(name_off);
  struct Lay { std::string name; uint8_t typ; uint32_t pos; };
  std::vector<Lay> lay;
  size_t pos = 24;
  uint32_t rp = 0;
  for (uint32_t i = 0; i < ncols; i++) {
    if (pos + 5 > rows_off) fail("bad @UTF schema");
    Col c{str(uint32_t(be(t + pos + 1, 4))), t[pos], {}};
    pos += 5;
    uint8_t typ = c.flags & 0x0f, st = c.flags & 0xf0;
    if (typ > T_DATA) fail("bad @UTF column type");
    if (st == CONST || st == CONST2) c.konst = val(typ, pos), pos += kSizes[typ];
    else if (st == PERROW) lay.push_back({c.name, typ, rp}), rp += kSizes[typ];
    else if (st != ZERO) fail("bad @UTF column storage");
    u.cols.push_back(std::move(c));
  }
  for (uint32_t r = 0; r < nrows; r++) {
    std::map<std::string, Val> row;
    for (const Lay& l : lay) row[l.name] = val(l.typ, rows_off + size_t(r) * row_len + l.pos);
    u.rows.push_back(std::move(row));
  }
  return u;
}

std::vector<uint8_t> build_utf(const Utf& u) {
  std::vector<uint8_t> strings{'<', 'N', 'U', 'L', 'L', '>', 0};
  std::map<std::string, uint32_t> index{{"<NULL>", 0}};
  auto sref = [&](const std::string& s) {
    auto it = index.find(s);
    if (it != index.end()) return it->second;
    uint32_t at = uint32_t(strings.size());
    index[s] = at;
    strings.insert(strings.end(), s.begin(), s.end());
    strings.push_back(0);
    return at;
  };
  std::vector<uint8_t> data;
  auto enc = [&](std::vector<uint8_t>& o, uint8_t typ, const Val& v) {
    if (typ == T_STR) put_be(o, sref(v.s), 4);  // "" is its own string (CRI's tables use both "" and "<NULL>")
    else if (typ == T_DATA) {
      uint32_t off = uint32_t(data.size());
      data.insert(data.end(), v.d.begin(), v.d.end());
      while (data.size() % 8) data.push_back(0);
      put_be(o, v.d.empty() ? 0 : off, 4);
      put_be(o, v.d.size(), 4);
    } else put_be(o, v.u, kSizes[typ]);
  };
  uint32_t name_ref = sref(u.name);
  std::vector<uint8_t> schema, rows;
  std::vector<std::pair<std::string, uint8_t>> perrow;
  for (const Col& c : u.cols) {
    schema.push_back(c.flags);
    put_be(schema, sref(c.name), 4);
    uint8_t typ = c.flags & 0x0f, st = c.flags & 0xf0;
    if (st == CONST || st == CONST2) enc(schema, typ, c.konst);
    else if (st == PERROW) perrow.push_back({c.name, typ});
  }
  uint32_t row_len = 0;
  for (auto& p : perrow) row_len += kSizes[p.second];
  static const Val kEmpty{0, "<NULL>", {}};
  for (const auto& r : u.rows)
    for (auto& [name, typ] : perrow) {
      auto it = r.find(name);
      enc(rows, typ, it == r.end() ? kEmpty : it->second);
    }
  uint32_t rows_off = uint32_t(24 + schema.size()), strings_off = uint32_t(rows_off + rows.size());
  uint32_t data_off = uint32_t(strings_off + strings.size());
  while (data_off % 8) strings.push_back(0), data_off++;
  std::vector<uint8_t> body;
  put_be(body, 0, 2);
  put_be(body, rows_off, 2);
  put_be(body, strings_off, 4);
  put_be(body, data_off, 4);
  put_be(body, name_ref, 4);
  put_be(body, u.cols.size(), 2);
  put_be(body, row_len, 2);
  put_be(body, u.rows.size(), 4);
  body.insert(body.end(), schema.begin(), schema.end());
  body.insert(body.end(), rows.begin(), rows.end());
  body.insert(body.end(), strings.begin(), strings.end());
  body.insert(body.end(), data.begin(), data.end());
  std::vector<uint8_t> out{'@', 'U', 'T', 'F'};
  put_be(out, body.size(), 4);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

struct File {
  std::FILE* f = nullptr;
  explicit File(const std::string& p, const char* mode) : f(std::fopen(p.c_str(), mode)) {}
  ~File() { if (f) std::fclose(f); }
  void seek(uint64_t off) {
#ifdef _WIN32
    if (_fseeki64(f, int64_t(off), SEEK_SET) != 0) fail("seek failed");
#else
    if (fseeko(f, off_t(off), SEEK_SET) != 0) fail("seek failed");
#endif
  }
  std::vector<uint8_t> read(uint64_t off, size_t n) {
    std::vector<uint8_t> b(n);
    seek(off);
    if (n && std::fread(b.data(), 1, n, f) != n) fail("read failed (file shorter than its table says)");
    return b;
  }
};

std::vector<uint8_t> packet(File& f, uint64_t off, const char magic[4]) {
  auto head = f.read(off, 16);
  if (std::memcmp(head.data(), magic, 4) != 0) fail(std::string("not a CPK archive (no ") + magic + " packet)");
  uint64_t n = 0;
  for (int i = 7; i >= 0; i--) n = n << 8 | head[8 + i];
  if (n > (256u << 20)) fail("CPK table too large");
  return f.read(off + 16, size_t(n));
}
std::vector<uint8_t> make_packet(const char magic[4], const std::vector<uint8_t>& utf) {
  std::vector<uint8_t> o(magic, magic + 4);
  for (uint32_t v = 0xff, i = 0; i < 4; i++) o.push_back(uint8_t(v >> (8 * i)));
  for (int i = 0; i < 8; i++) o.push_back(uint8_t(uint64_t(utf.size()) >> (8 * i)));
  o.insert(o.end(), utf.begin(), utf.end());
  return o;
}

struct Cpk {
  std::unique_ptr<File> f;
  Utf hdr, toc;
  uint64_t base = 0;  // FileOffset origin
  explicit Cpk(const std::string& path) : f(std::make_unique<File>(path, "rb")) {
    if (!f->f) fail("cannot open " + path);
    hdr = parse_utf(packet(*f, 0, "CPK "));
    if (hdr.name != "CpkHeader" || hdr.rows.empty()) fail(path + ": unexpected CPK header");
    uint64_t toc_off = hdr.u(0, "TocOffset"), content = hdr.u(0, "ContentOffset");
    if (!toc_off) fail(path + ": CPK has no file name table");
    base = content ? std::min(toc_off, content) : toc_off;
    toc = parse_utf(packet(*f, toc_off, "TOC "));
  }
  long find(const std::string& dir, const std::string& name) {
    for (size_t r = 0; r < toc.rows.size(); r++)
      if (toc.rows[r]["DirName"].s == dir && toc.rows[r]["FileName"].s == name) return long(r);
    return -1;
  }
  uint64_t offset(size_t r) { return base + toc.u(r, "FileOffset"); }
};

uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) / a * a; }

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(uint8_t(c)));
  return s;
}

// Cue N (< 200) -> what cue 200 + N plays: the CueTable's ReferenceType / ReferenceIndex / Length cells copied,
// in place (fixed-width rows, no size change). Returns the number of cues changed.
int remap_orchestral(std::vector<uint8_t>& acb) {
  struct Lay { uint32_t rows_off, row_len, nrows, data_off; std::map<std::string, std::pair<uint8_t, long>> cols; };
  auto layout = [&](size_t base) {
    if (base + 32 > acb.size() || std::memcmp(&acb[base], "@UTF", 4) != 0) fail("bgm.acb: bad table");
    const uint8_t* t = &acb[base + 8];
    Lay l;
    l.rows_off = uint32_t(be(t + 2, 2));
    uint32_t strings_off = uint32_t(be(t + 4, 4));
    l.data_off = uint32_t(be(t + 8, 4));
    uint32_t ncols = uint32_t(be(t + 16, 2));
    l.row_len = uint32_t(be(t + 18, 2));
    l.nrows = uint32_t(be(t + 20, 4));
    size_t pos = 24;
    uint32_t rp = 0;
    for (uint32_t i = 0; i < ncols; i++) {
      uint8_t flags = t[pos];
      const char* s = reinterpret_cast<const char*>(t + strings_off + be(t + pos + 1, 4));
      pos += 5;
      uint8_t typ = flags & 0x0f, st = flags & 0xf0;
      if (st == CONST || st == CONST2) l.cols[s] = {typ, -long(pos) - 1}, pos += kSizes[typ];
      else if (st == PERROW) l.cols[s] = {typ, long(rp)}, rp += kSizes[typ];
    }
    return l;
  };
  Lay top = layout(0);
  auto ct = top.cols.find("CueTable");
  if (ct == top.cols.end() || ct->second.first != T_DATA) fail("bgm.acb: no cue table");
  size_t cell = ct->second.second >= 0 ? 8 + top.rows_off + size_t(ct->second.second) : size_t(-ct->second.second - 1) + 8;
  size_t cue_base = 8 + top.data_off + size_t(be(&acb[cell], 4));
  Lay cue = layout(cue_base);
  auto at = [&](uint32_t r, const char* name, int& n) -> uint8_t* {
    auto it = cue.cols.find(name);
    if (it == cue.cols.end() || it->second.second < 0) return nullptr;
    n = kSizes[it->second.first];
    return &acb[cue_base + 8 + cue.rows_off + size_t(r) * cue.row_len + size_t(it->second.second)];
  };
  std::map<uint64_t, uint32_t> by_id;
  for (uint32_t r = 0; r < cue.nrows; r++) {
    int n;
    uint8_t* p = at(r, "CueId", n);
    if (!p) fail("bgm.acb: no CueId column");
    by_id[be(p, n)] = r;
  }
  int changed = 0;
  for (auto& [id, r] : by_id) {
    auto alt = by_id.find(id + 200);
    if (id >= 200 || alt == by_id.end()) continue;
    for (const char* c : {"ReferenceType", "ReferenceIndex", "Length"}) {
      int n, n2;
      uint8_t *dst = at(r, c, n), *src = at(alt->second, c, n2);
      if (dst && src) std::memcpy(dst, src, size_t(n));
    }
    changed++;
  }
  return changed;
}

struct Entry {
  std::map<std::string, Val> row;
  bool from_base;
  uint64_t src_off, size;    // base archive: absolute offset; Pro archive (awb) the same; memory: unused
  const std::vector<uint8_t>* mem = nullptr;
  long etoc_row = -1;
  std::string key;  // sort key: lower-case dir/name (CRI tools sort the TOC by path)
};

}  // namespace

std::string build_pro_music(const std::string& vita_patch_cpk, const std::string& pro_cpk, const std::string& out_dir,
                            bool orchestral, Progress* progress) {
  try {
    Cpk vita(vita_patch_cpk), pro(pro_cpk);
    if (vita.hdr.u(0, "ItocOffset") || vita.hdr.u(0, "GtocOffset")) fail("unexpected Vita patch archive layout");
    long acb_r = pro.find("snd", "bgm.acb"), awb_r = pro.find("snd", "bgm.awb");
    if (acb_r < 0 || awb_r < 0) fail("Pro DRACRO.CPK has no snd/bgm.acb + snd/bgm.awb (is it the PS4 game's DRACRO.CPK?)");
    for (long r : {acb_r, awb_r}) {
      auto& row = pro.toc.rows[size_t(r)];
      if (row.count("ExtractSize") && row["ExtractSize"].u != row["FileSize"].u)
        fail("Pro's snd/bgm files are compressed in this dump (not supported)");
    }
    std::vector<uint8_t> acb = pro.f->read(pro.offset(size_t(acb_r)), size_t(pro.toc.u(size_t(acb_r), "FileSize")));
    uint64_t awb_off = pro.offset(size_t(awb_r)), awb_size = pro.toc.u(size_t(awb_r), "FileSize");
    if (std::memcmp(pro.f->read(awb_off, 4).data(), "AFS2", 4) != 0) fail("Pro snd/bgm.awb is not an AFS2 wave bank");
    if (orchestral && remap_orchestral(acb) == 0) fail("Pro bgm.acb has no 200+ cues (not the expected Pro version?)");

    Utf& h = vita.hdr;
    const uint64_t align = h.u(0, "Align") ? h.u(0, "Align") : 0x800;
    std::vector<Entry> entries;
    for (size_t r = 0; r < vita.toc.rows.size(); r++)
      entries.push_back({vita.toc.rows[r], true, vita.offset(r), vita.toc.u(r, "FileSize"), nullptr, long(r), {}});
    int64_t d_packed = 0, d_data = 0;
    auto add = [&](const char* name, uint64_t off, uint64_t size, const std::vector<uint8_t>* mem) {
      auto it = std::find_if(entries.begin(), entries.end(),
                             [&](Entry& e) { return e.row["DirName"].s == "snd" && e.row["FileName"].s == name; });
      Entry* e;
      if (it != entries.end()) {
        e = &*it;
        d_packed -= int64_t(e->row["FileSize"].u), d_data -= int64_t(e->row["ExtractSize"].u);
      } else {
        uint64_t id = 0;
        for (Entry& x : entries) id = std::max(id, x.row["ID"].u + 1);
        Entry copy{entries.back().row, false, 0, 0, nullptr, -1, {}};
        entries.push_back(std::move(copy));
        e = &entries.back();
        e->row["DirName"].s = "snd";
        e->row["FileName"].s = name;
        e->row["ID"].u = id;
      }
      e->row["FileSize"].u = size;
      e->row["ExtractSize"].u = size;
      d_packed += int64_t(size), d_data += int64_t(size);
      e->from_base = false, e->src_off = off, e->size = size, e->mem = mem;
    };
    add("bgm.acb", 0, acb.size(), &acb);
    add("bgm.awb", awb_off, awb_size, nullptr);
    for (Entry& e : entries) e.key = lower(e.row["DirName"].s + "/" + e.row["FileName"].s);
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.key < b.key; });
    for (size_t i = 0; i < entries.size(); i++) entries[i].row["ID"].u = i;

    const uint64_t toc_off = 0x800;
    Utf toc = vita.toc;
    toc.rows.clear();
    for (Entry& e : entries) e.row["FileOffset"].u = 0, toc.rows.push_back(e.row);
    const uint64_t toc_len = 16 + build_utf(toc).size();
    const uint64_t content = align_up(toc_off + toc_len, align);
    uint64_t pos = content;
    toc.rows.clear();
    for (Entry& e : entries) {
      e.row["FileOffset"].u = pos - toc_off;
      toc.rows.push_back(e.row);
      pos = align_up(pos + e.size, align);
    }
    std::vector<uint8_t> toc_pkt = make_packet("TOC ", build_utf(toc));
    if (toc_pkt.size() != toc_len) fail("internal: TOC size changed");

    h.u(0, "TocOffset") = toc_off;
    h.u(0, "TocSize") = toc_pkt.size();
    h.u(0, "ContentOffset") = content;
    h.u(0, "ContentSize") = pos - content;
    h.u(0, "Files") = entries.size();
    if (h.rows[0].count("EnabledPackedSize")) {
      h.u(0, "EnabledPackedSize") += uint64_t(d_packed);
      h.u(0, "EnabledDataSize") += uint64_t(d_data);
    }
    std::vector<uint8_t> etoc_pkt;
    if (h.u(0, "EtocOffset")) {
      Utf etoc = parse_utf(packet(*vita.f, h.u(0, "EtocOffset"), "ETOC"));
      if (etoc.rows.empty()) fail("empty ETOC");
      std::vector<std::map<std::string, Val>> rows;
      for (Entry& e : entries) {
        std::map<std::string, Val> r;
        r["UpdateDateTime"].u = e.etoc_row >= 0 && size_t(e.etoc_row) < etoc.rows.size()
                                    ? etoc.rows[size_t(e.etoc_row)]["UpdateDateTime"].u
                                    : etoc.rows[0]["UpdateDateTime"].u;
        r["LocalDir"].s = e.row["DirName"].s;
        rows.push_back(r);
      }
      rows.push_back(etoc.rows.back());
      etoc.rows = rows;
      etoc_pkt = make_packet("ETOC", build_utf(etoc));
      h.u(0, "EtocOffset") = pos;
      h.u(0, "EtocSize") = etoc_pkt.size();
    }
    std::vector<uint8_t> hdr_pkt = make_packet("CPK ", build_utf(h));
    if (hdr_pkt.size() > 0x7fa) fail("CPK header too large");

    std::error_code ec;
    fs::create_directories(out_dir, ec);
    const std::string out = (fs::path(out_dir) / "DRACRO_PATCH.CPK").string(), tmp = out + ".part";
    if (progress) progress->total = pos + etoc_pkt.size(), progress->done = 0;
    {
      File o(tmp, "wb");
      if (!o.f) fail("cannot write " + tmp);
      auto put = [&](const uint8_t* p, size_t n) {
        if (n && std::fwrite(p, 1, n, o.f) != n) fail("write failed (storage full?)");
        if (progress) progress->done += n;
      };
      std::vector<uint8_t> zero(0x10000, 0);
      auto pad_to = [&](uint64_t at, uint64_t& cur) {
        while (cur < at) {
          size_t n = size_t(std::min<uint64_t>(at - cur, zero.size()));
          put(zero.data(), n), cur += n;
        }
      };
      uint64_t cur = 0;
      put(hdr_pkt.data(), hdr_pkt.size()), cur += hdr_pkt.size();
      pad_to(0x7fa, cur);
      put(reinterpret_cast<const uint8_t*>("(c)CRI"), 6), cur += 6;
      put(toc_pkt.data(), toc_pkt.size()), cur += toc_pkt.size();
      pad_to(content, cur);
      std::vector<uint8_t> buf(1 << 22);
      for (Entry& e : entries) {
        pad_to(toc_off + e.row["FileOffset"].u, cur);
        if (e.mem) {
          put(e.mem->data(), e.mem->size()), cur += e.mem->size();
          continue;
        }
        File& src = e.from_base ? *vita.f : *pro.f;
        src.seek(e.src_off);
        for (uint64_t left = e.size; left;) {
          size_t n = size_t(std::min<uint64_t>(left, buf.size()));
          if (std::fread(buf.data(), 1, n, src.f) != n) fail("read failed while copying");
          put(buf.data(), n), cur += n, left -= n;
        }
      }
      pad_to(pos, cur);
      put(etoc_pkt.data(), etoc_pkt.size());
      if (std::fflush(o.f) != 0) fail("write failed (storage full?)");
    }
    fs::remove(out, ec);
    fs::rename(tmp, out, ec);
    if (ec) fail("cannot rename " + tmp + ": " + ec.message());
    return "";
  } catch (const std::exception& e) {
    std::error_code ec;
    fs::remove((fs::path(out_dir) / "DRACRO_PATCH.CPK.part"), ec);
    return e.what();
  }
}

}  // namespace patch
