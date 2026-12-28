#pragma once
// Self-contained streaming RFC 1951 DEFLATE + ZIP extractor for UWP AppContainer.
// Zero external dependencies, works on x64, ARM64, and ARM32 Windows 10 Mobile.

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace horizon_uwp::minizip {

namespace detail {

struct BitReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;

    bool ensure(int n) {
        while (bitcnt < n) {
            if (pos >= size) return false;
            bitbuf |= static_cast<uint32_t>(data[pos++]) << bitcnt;
            bitcnt += 8;
        }
        return true;
    }

    uint32_t read_bits(int n) {
        if (n == 0) return 0;
        if (!ensure(n)) return 0;
        uint32_t v = bitbuf & ((1u << n) - 1u);
        bitbuf >>= n;
        bitcnt -= n;
        return v;
    }

    void align_byte() {
        int drop = bitcnt & 7;
        bitbuf >>= drop;
        bitcnt -= drop;
    }
};

struct HuffTable {
    static constexpr int MAX_BITS = 15;
    int count[MAX_BITS + 1] = {};
    int offsets[MAX_BITS + 1] = {};
    uint16_t symbols[320] = {};

    bool build(const uint8_t* lengths, int num_syms) {
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > MAX_BITS) return false;
            if (lengths[i] > 0) count[lengths[i]]++;
        }
        offsets[1] = 0;
        for (int b = 1; b < MAX_BITS; ++b) {
            offsets[b + 1] = offsets[b] + count[b];
        }
        int next[MAX_BITS + 1];
        std::memcpy(next, offsets, sizeof(next));
        for (int i = 0; i < num_syms; ++i) {
            int len = lengths[i];
            if (len > 0) {
                symbols[next[len]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    int decode(BitReader& br) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            if (!br.ensure(1)) return -1;
            code |= static_cast<int>(br.read_bits(1));
            int c = count[len];
            if (code - c < first) {
                return symbols[index + (code - first)];
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
};

inline bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, size_t expected_size = 0) {
    static const uint16_t len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t len_extra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t dist_extra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t cl_order[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    out.clear();
    if (expected_size > 0 && expected_size <= 256 * 1024 * 1024) {
        out.reserve(expected_size);
    }

    BitReader br{src, src_len};
    HuffTable fixed_lit, fixed_dist;
    bool fixed_built = false;

    for (;;) {
        if (!br.ensure(3)) return false;
        uint32_t bfinal = br.read_bits(1);
        uint32_t btype = br.read_bits(2);
        if (btype == 0) {
            br.align_byte();
            if (!br.ensure(32)) return false;
            uint16_t len = static_cast<uint16_t>(br.read_bits(16));
            uint16_t nlen = static_cast<uint16_t>(br.read_bits(16));
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
            // After align + 32 bits, bitcnt is 0 so br.pos is exact
            if (br.pos + len > br.size) return false;
            out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
            br.pos += len;
        } else if (btype == 1 || btype == 2) {
            HuffTable dyn_lit, dyn_dist;
            const HuffTable* lit_tbl = nullptr;
            const HuffTable* dist_tbl = nullptr;
            if (btype == 1) {
                if (!fixed_built) {
                    uint8_t ll[288];
                    for (int i = 0; i <= 143; ++i) ll[i] = 8;
                    for (int i = 144; i <= 255; ++i) ll[i] = 9;
                    for (int i = 256; i <= 279; ++i) ll[i] = 7;
                    for (int i = 280; i <= 287; ++i) ll[i] = 8;
                    fixed_lit.build(ll, 288);
                    uint8_t dl[32];
                    for (int i = 0; i < 32; ++i) dl[i] = 5;
                    fixed_dist.build(dl, 32);
                    fixed_built = true;
                }
                lit_tbl = &fixed_lit;
                dist_tbl = &fixed_dist;
            } else {
                if (!br.ensure(14)) return false;
                int hlit = static_cast<int>(br.read_bits(5)) + 257;
                int hdist = static_cast<int>(br.read_bits(5)) + 1;
                int hclen = static_cast<int>(br.read_bits(4)) + 4;
                if (hlit > 286 || hdist > 30) return false;
                uint8_t cl_len[19] = {};
                for (int i = 0; i < hclen; ++i) {
                    cl_len[cl_order[i]] = static_cast<uint8_t>(br.read_bits(3));
                }
                HuffTable cl_tbl;
                if (!cl_tbl.build(cl_len, 19)) return false;
                uint8_t lengths[320] = {};
                int total = hlit + hdist;
                int idx = 0;
                while (idx < total) {
                    int sym = cl_tbl.decode(br);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        lengths[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        int rep = static_cast<int>(br.read_bits(2)) + 3;
                        uint8_t prev = lengths[idx - 1];
                        while (rep-- > 0 && idx < total) lengths[idx++] = prev;
                    } else if (sym == 17) {
                        int rep = static_cast<int>(br.read_bits(3)) + 3;
                        while (rep-- > 0 && idx < total) lengths[idx++] = 0;
                    } else if (sym == 18) {
                        int rep = static_cast<int>(br.read_bits(7)) + 11;
                        while (rep-- > 0 && idx < total) lengths[idx++] = 0;
                    } else {
                        return false;
                    }
                }
                if (!dyn_lit.build(lengths, hlit)) return false;
                if (!dyn_dist.build(lengths + hlit, hdist)) return false;
                lit_tbl = &dyn_lit;
                dist_tbl = &dyn_dist;
            }

            for (;;) {
                int sym = lit_tbl->decode(br);
                if (sym < 0) return false;
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) return false;
                    size_t length = len_base[li] + br.read_bits(len_extra[li]);
                    int di = dist_tbl->decode(br);
                    if (di < 0 || di >= 30) return false;
                    size_t dist = dist_base[di] + br.read_bits(dist_extra[di]);
                    if (dist == 0 || dist > out.size()) return false;
                    size_t start = out.size() - dist;
                    out.reserve(out.size() + length);
                    for (size_t k = 0; k < length; ++k) {
                        out.push_back(out[start + k]);
                    }
                }
            }
        } else {
            return false;
        }
        if (bfinal) break;
    }
    return true;
}

inline uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline void ensure_parent_dirs(const std::wstring& file_path) {
    size_t pos = 0;
    while ((pos = file_path.find(L'\\', pos)) != std::wstring::npos) {
        if (pos > 2) {
            std::wstring sub = file_path.substr(0, pos);
            CreateDirectoryW(sub.c_str(), nullptr);
        }
        ++pos;
    }
}

inline bool read_file_slice(HANDLE h, uint64_t offset, uint8_t* dst, size_t len) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    size_t done = 0;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>((std::min)(len - done, static_cast<size_t>(1 << 20)));
        DWORD got = 0;
        if (!ReadFile(h, dst + done, chunk, &got, nullptr) || got == 0) return false;
        done += got;
    }
    return true;
}

} // namespace detail

// Extracts entries matching `filter(entry_name_utf8)` from `zip_path` into `dest_root`.
// Uses ZIP central directory so data descriptors (streaming JARs) are handled 100% accurately.
inline bool extract_zip_filtered(
    const std::wstring& zip_path,
    const std::wstring& dest_root,
    const std::function<bool(const std::string&)>& filter,
    const std::function<void(uint64_t done, uint64_t total)>& on_progress,
    std::wstring& error_out) {
    HANDLE h = CreateFile2(zip_path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error_out = L"Could not open archive: " + zip_path;
        return false;
    }
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 22) {
        CloseHandle(h);
        error_out = L"Archive is empty or truncated.";
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(fsz.QuadPart);
    const size_t tail_len = static_cast<size_t>((std::min)(file_size, static_cast<uint64_t>(65557)));
    std::vector<uint8_t> tail(tail_len);
    if (!detail::read_file_slice(h, file_size - tail_len, tail.data(), tail_len)) {
        CloseHandle(h);
        error_out = L"Failed to read archive trailer.";
        return false;
    }

    int eocd_pos = -1;
    for (int i = static_cast<int>(tail_len) - 22; i >= 0; --i) {
        if (detail::rd32(tail.data() + i) == 0x06054b50u) {
            eocd_pos = i;
            break;
        }
    }
    if (eocd_pos < 0) {
        CloseHandle(h);
        error_out = L"Invalid ZIP archive (missing EOCD).";
        return false;
    }
    const uint16_t total_entries = detail::rd16(tail.data() + eocd_pos + 10);
    const uint32_t cd_size = detail::rd32(tail.data() + eocd_pos + 12);
    const uint32_t cd_offset = detail::rd32(tail.data() + eocd_pos + 16);
    if (static_cast<uint64_t>(cd_offset) + cd_size > file_size) {
        CloseHandle(h);
        error_out = L"Corrupt ZIP central directory.";
        return false;
    }

    std::vector<uint8_t> cd(cd_size);
    if (!detail::read_file_slice(h, cd_offset, cd.data(), cd_size)) {
        CloseHandle(h);
        error_out = L"Failed to read ZIP central directory.";
        return false;
    }

    std::vector<uint8_t> comp_buf;
    std::vector<uint8_t> out_buf;
    size_t pos = 0;
    uint64_t extracted = 0;
    for (uint16_t ei = 0; ei < total_entries && pos + 46 <= cd_size; ++ei) {
        if (detail::rd32(cd.data() + pos) != 0x02014b50u) break;
        const uint16_t method = detail::rd16(cd.data() + pos + 10);
        const uint32_t comp_size = detail::rd32(cd.data() + pos + 20);
        const uint32_t uncomp_size = detail::rd32(cd.data() + pos + 24);
        const uint16_t name_len = detail::rd16(cd.data() + pos + 28);
        const uint16_t extra_len = detail::rd16(cd.data() + pos + 30);
        const uint16_t comment_len = detail::rd16(cd.data() + pos + 32);
        const uint32_t local_off = detail::rd32(cd.data() + pos + 42);
        if (pos + 46 + name_len > cd_size) break;

        std::string name(reinterpret_cast<const char*>(cd.data() + pos + 46), name_len);
        pos += 46 + name_len + extra_len + comment_len;

        if (name.empty() || name.back() == '/') continue;
        if (name.find("..") != std::string::npos || name[0] == '/' || name[0] == '\\') continue;
        if (filter && !filter(name)) continue;

        uint8_t lhdr[30];
        if (!detail::read_file_slice(h, local_off, lhdr, 30) || detail::rd32(lhdr) != 0x04034b50u) {
            CloseHandle(h);
            error_out = L"Corrupt local ZIP entry.";
            return false;
        }
        const uint64_t data_off = static_cast<uint64_t>(local_off) + 30 +
                                  detail::rd16(lhdr + 26) + detail::rd16(lhdr + 28);
        if (data_off + comp_size > file_size) {
            CloseHandle(h);
            error_out = L"Truncated ZIP entry data.";
            return false;
        }

        comp_buf.resize(comp_size);
        if (comp_size > 0 && !detail::read_file_slice(h, data_off, comp_buf.data(), comp_size)) {
            CloseHandle(h);
            error_out = L"Failed to read ZIP entry data.";
            return false;
        }

        const uint8_t* write_ptr = nullptr;
        size_t write_len = 0;
        if (method == 0) {
            write_ptr = comp_buf.data();
            write_len = comp_size;
        } else if (method == 8) {
            if (!detail::inflate_raw(comp_buf.data(), comp_size, out_buf, uncomp_size)) {
                CloseHandle(h);
                error_out = L"DEFLATE decompression failed.";
                return false;
            }
            write_ptr = out_buf.data();
            write_len = out_buf.size();
        } else {
            continue;
        }

        std::wstring rel_w;
        rel_w.reserve(name.size());
        for (char c : name) rel_w.push_back(c == '/' ? L'\\' : static_cast<wchar_t>(static_cast<unsigned char>(c)));
        const std::wstring dest_file = dest_root + L"\\" + rel_w;
        detail::ensure_parent_dirs(dest_file);
        HANDLE out_h = CreateFile2(dest_file.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
        if (out_h == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            CloseHandle(h);
            error_out = L"Could not write extracted file (err=" + std::to_wstring(err) + L"): " + dest_file;
            return false;
        }
        size_t written_total = 0;
        while (written_total < write_len) {
            DWORD chunk = static_cast<DWORD>((std::min)(write_len - written_total, static_cast<size_t>(1 << 20)));
            DWORD wr = 0;
            if (!WriteFile(out_h, write_ptr + written_total, chunk, &wr, nullptr) || wr == 0) {
                const DWORD err = GetLastError();
                CloseHandle(out_h);
                CloseHandle(h);
                error_out = L"WriteFile failed (err=" + std::to_wstring(err) + L"): " + dest_file;
                return false;
            }
            written_total += wr;
        }
        CloseHandle(out_h);

        ++extracted;
        if (on_progress && (extracted % 100 == 0 || ei + 1 == total_entries)) {
            on_progress(ei + 1, total_entries);
        }
    }

    CloseHandle(h);
    return true;
}

// Builds a portable HZDATA v2 `horizon-data.bin` from `assets/`, `data/`, and
// `worldgen/structure/` (excluding `.ogg`) so Horizon opens 1 archive handle
// instead of ~22,000 loose files (dramatically faster boot and lower peak RAM
// on Windows 10 Mobile / Lumia 950 XL).
inline bool build_portable_horizon_data_bin(
    const std::wstring& ver_dir,
    const std::function<void(uint64_t done, uint64_t total)>& on_progress = nullptr) {
    auto write_all = [](HANDLE fh, const void* data, size_t len) -> bool {
        const auto* p = static_cast<const uint8_t*>(data);
        size_t off = 0;
        while (off < len) {
            DWORD chunk = static_cast<DWORD>((std::min)(len - off, static_cast<size_t>(1 << 20)));
            DWORD wr = 0;
            if (!WriteFile(fh, p + off, chunk, &wr, nullptr) || wr == 0) return false;
            off += wr;
        }
        return true;
    };
    auto pad8 = [](uint64_t n) -> uint64_t { return (n + 7ULL) & ~7ULL; };

    // Read horizon-resources.json
    const std::wstring src_path = ver_dir + L"\\horizon-resources.json";
    HANDLE hs = CreateFile2(src_path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    if (hs == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER src_sz{};
    if (!GetFileSizeEx(hs, &src_sz) || src_sz.QuadPart <= 0 || src_sz.QuadPart > (4LL << 20)) {
        CloseHandle(hs);
        return false;
    }
    std::vector<uint8_t> source_bytes(static_cast<size_t>(src_sz.QuadPart));
    DWORD rd = 0;
    const bool src_ok = ReadFile(hs, source_bytes.data(), static_cast<DWORD>(source_bytes.size()), &rd, nullptr) &&
                        rd == source_bytes.size();
    CloseHandle(hs);
    if (!src_ok) return false;

    struct PackedItem {
        std::string rel_utf8;
        std::wstring full_path;
        uint64_t size;
    };
    std::vector<PackedItem> items;
    items.reserve(24000);

    std::function<void(const std::wstring&, const std::string&)> walk =
        [&](const std::wstring& dir_path, const std::string& rel_prefix) {
            WIN32_FIND_DATAW fd{};
            HANDLE hf = FindFirstFileExW((dir_path + L"\\*").c_str(), FindExInfoBasic, &fd,
                                         FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (hf == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.cFileName[0] == L'.' &&
                    (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                    continue;
                }
                const std::wstring child_w = dir_path + L"\\" + fd.cFileName;
                int utf8_len = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nullptr, 0, nullptr, nullptr);
                if (utf8_len <= 1) continue;
                std::string name_u8(static_cast<size_t>(utf8_len - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, &name_u8[0], utf8_len - 1, nullptr, nullptr);
                const std::string rel = rel_prefix.empty() ? name_u8 : (rel_prefix + "/" + name_u8);
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    walk(child_w, rel);
                } else {
                    if (rel.size() >= 4 && rel.compare(rel.size() - 4, 4, ".ogg") == 0) continue;
                    const uint64_t fsz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                    items.push_back(PackedItem{ rel, child_w, fsz });
                }
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        };

    walk(ver_dir + L"\\assets", "assets");
    walk(ver_dir + L"\\data", "data");
    walk(ver_dir + L"\\worldgen\\structure", "worldgen/structure");
    if (items.empty()) return false;

    std::sort(items.begin(), items.end(), [](const PackedItem& a, const PackedItem& b) {
        return a.rel_utf8 < b.rel_utf8;
    });

    std::string pool;
    pool.reserve(items.size() * 64);
    for (const auto& it : items) pool.append(it.rel_utf8);

    const char root_tag[8] = { 'p', 'o', 'r', 't', 'a', 'b', 'l', 'e' };
    const uint64_t root_len = 8;
    const uint64_t source_len = source_bytes.size();
    const uint64_t pool_len = pool.size();
    const uint32_t count = static_cast<uint32_t>(items.size());
    const uint64_t index_len = static_cast<uint64_t>(count) * 24ULL;
    const uint64_t index_end = 40ULL + pad8(root_len) + pad8(source_len) + index_len + pad8(pool_len);

    const std::wstring out_path = ver_dir + L"\\horizon-data.bin";
    HANDLE ho = CreateFile2(out_path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
    if (ho == INVALID_HANDLE_VALUE) return false;

    uint8_t hdr[40] = {};
    memcpy(hdr, "HZDATA\0\0", 8);
    const uint32_t ver = 2;
    memcpy(hdr + 8, &ver, 4);
    memcpy(hdr + 12, &count, 4);
    memcpy(hdr + 16, &root_len, 8);
    memcpy(hdr + 24, &source_len, 8);
    memcpy(hdr + 32, &pool_len, 8);

    const uint8_t zeros[8] = {};
    bool ok = write_all(ho, hdr, 40) &&
              write_all(ho, root_tag, 8) &&
              write_all(ho, source_bytes.data(), source_bytes.size()) &&
              write_all(ho, zeros, static_cast<size_t>(pad8(source_len) - source_len));

    if (ok) {
        std::vector<uint8_t> entry_buf(static_cast<size_t>(index_len));
        uint32_t name_off = 0;
        uint64_t data_off = index_end;
        for (size_t i = 0; i < items.size(); ++i) {
            const uint32_t nlen = static_cast<uint32_t>(items[i].rel_utf8.size());
            const uint64_t dlen = items[i].size;
            uint8_t* e = entry_buf.data() + i * 24;
            memcpy(e + 0, &name_off, 4);
            memcpy(e + 4, &nlen, 4);
            memcpy(e + 8, &data_off, 8);
            memcpy(e + 16, &dlen, 8);
            name_off += nlen;
            data_off += dlen;
        }
        ok = write_all(ho, entry_buf.data(), entry_buf.size()) &&
             write_all(ho, pool.data(), pool.size()) &&
             write_all(ho, zeros, static_cast<size_t>(pad8(pool_len) - pool_len));
    }

    if (ok) {
        std::vector<uint8_t> io_buf(64 * 1024);
        for (size_t i = 0; i < items.size() && ok; ++i) {
            if (items[i].size > 0) {
                HANDLE hi = CreateFile2(items[i].full_path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
                if (hi == INVALID_HANDLE_VALUE) { ok = false; break; }
                uint64_t rem = items[i].size;
                while (rem > 0) {
                    DWORD to_read = static_cast<DWORD>((std::min)(rem, static_cast<uint64_t>(io_buf.size())));
                    DWORD got = 0;
                    if (!ReadFile(hi, io_buf.data(), to_read, &got, nullptr) || got == 0) { ok = false; break; }
                    if (!write_all(ho, io_buf.data(), got)) { ok = false; break; }
                    rem -= got;
                }
                CloseHandle(hi);
            }
            if (on_progress && ((i + 1) % 400 == 0 || i + 1 == items.size())) {
                on_progress(i + 1, items.size());
            }
        }
    }

    CloseHandle(ho);
    if (!ok) DeleteFileW(out_path.c_str());
    return ok;
}

} // namespace horizon_uwp::minizip
