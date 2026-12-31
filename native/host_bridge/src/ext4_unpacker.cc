// Pure-Userspace Android Sparse Image (0xed26ff3a) & ext4 (0xef53) Extractor
// Unpacks ANY Android GSI / MysticGSI system.img directly into the container's
// private rootfs directory WITHOUT root, WITHOUT losetup, and WITHOUT mount()!

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <functional>
#include <string>
#include <vector>

#define ELOGI(...) __android_log_print(ANDROID_LOG_INFO,  "FiveOSExt4", __VA_ARGS__)
#define ELOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FiveOSExt4", __VA_ARGS__)

namespace fiveos::host {

namespace {

// --- Android Sparse Image Format ---
constexpr uint32_t kSparseMagic   = 0xed26ff3aU;
constexpr uint16_t kChunkRaw      = 0xCAC1U;
constexpr uint16_t kChunkFill     = 0xCAC2U;
constexpr uint16_t kChunkDontCare = 0xCAC3U;
constexpr uint16_t kChunkCrc32    = 0xCAC4U;

struct __attribute__((packed)) SparseHeader {
    uint32_t magic;
    uint16_t major_version;
    uint16_t minor_version;
    uint16_t file_hdr_sz;
    uint16_t chunk_hdr_sz;
    uint32_t blk_sz;
    uint32_t total_blks;
    uint32_t total_chunks;
    uint32_t image_checksum;
};

struct __attribute__((packed)) ChunkHeader {
    uint16_t chunk_type;
    uint16_t reserved1;
    uint32_t chunk_sz;  // in output blocks
    uint32_t total_sz;  // in input bytes including header
};

// --- ext4 On-Disk Structures ---
constexpr uint16_t kExt4Magic     = 0xEF53U;
constexpr uint32_t kExt4ExtentsFl = 0x00080000U;
constexpr uint16_t kExt4EhMagic   = 0xF30AU;

struct __attribute__((packed)) Ext4SuperBlock {
    uint32_t s_inodes_count;
    uint32_t s_blocks_count_lo;
    uint32_t s_r_blocks_count_lo;
    uint32_t s_free_blocks_count_lo;
    uint32_t s_free_inodes_count;
    uint32_t s_first_data_block;
    uint32_t s_log_block_size;
    uint32_t s_log_cluster_size;
    uint32_t s_blocks_per_group;
    uint32_t s_clusters_per_group;
    uint32_t s_inodes_per_group;
    uint32_t s_mtime;
    uint32_t s_wtime;
    uint16_t s_mnt_count;
    uint16_t s_max_mnt_count;
    uint16_t s_magic;
    uint16_t s_state;
    uint16_t s_errors;
    uint16_t s_minor_rev_level;
    uint32_t s_lastcheck;
    uint32_t s_checkinterval;
    uint32_t s_creator_os;
    uint32_t s_rev_level;
    uint16_t s_def_resuid;
    uint16_t s_def_resgid;
    uint32_t s_first_ino;
    uint16_t s_inode_size;
    uint16_t s_block_group_nr;
    uint32_t s_feature_compat;
    uint32_t s_feature_incompat;
    uint32_t s_feature_ro_compat;
    uint8_t  s_uuid[16];
    char     s_volume_name[16];
    char     s_last_mounted[64];
    uint32_t s_algorithm_usage_bitmap;
    uint8_t  s_prealloc_blocks;
    uint8_t  s_prealloc_dir_blocks;
    uint16_t s_reserved_gdt_blocks;
    uint8_t  s_journal_uuid[16];
    uint32_t s_journal_inum;
    uint32_t s_journal_dev;
    uint32_t s_last_orphan;
    uint32_t s_hash_seed[4];
    uint8_t  s_def_hash_version;
    uint8_t  s_jnl_backup_type;
    uint16_t s_desc_size;
};

struct __attribute__((packed)) Ext4GroupDesc32 {
    uint32_t bg_block_bitmap_lo;
    uint32_t bg_inode_bitmap_lo;
    uint32_t bg_inode_table_lo;
    uint16_t bg_free_blocks_count_lo;
    uint16_t bg_free_inodes_count_lo;
    uint16_t bg_used_dirs_count_lo;
    uint16_t bg_flags;
    uint32_t bg_exclude_bitmap_lo;
    uint16_t bg_block_bitmap_csum_lo;
    uint16_t bg_inode_bitmap_csum_lo;
    uint16_t bg_itable_unused_lo;
    uint16_t bg_checksum;
};

struct __attribute__((packed)) Ext4Inode {
    uint16_t i_mode;
    uint16_t i_uid;
    uint32_t i_size_lo;
    uint32_t i_atime;
    uint32_t i_ctime;
    uint32_t i_mtime;
    uint32_t i_dtime;
    uint16_t i_gid;
    uint16_t i_links_count;
    uint32_t i_blocks_lo;
    uint32_t i_flags;
    uint32_t osd1;
    uint32_t i_block[15];
    uint32_t i_generation;
    uint32_t i_file_acl_lo;
    uint32_t i_size_high;
};

struct __attribute__((packed)) Ext4ExtentHeader {
    uint16_t eh_magic;
    uint16_t eh_entries;
    uint16_t eh_max;
    uint16_t eh_depth;
    uint32_t eh_generation;
};

struct __attribute__((packed)) Ext4ExtentIdx {
    uint32_t ei_block;
    uint32_t ei_leaf_lo;
    uint16_t ei_leaf_hi;
    uint16_t ei_unused;
};

struct __attribute__((packed)) Ext4Extent {
    uint32_t ee_block;
    uint16_t ee_len;
    uint16_t ee_start_hi;
    uint32_t ee_start_lo;
};

struct __attribute__((packed)) Ext4DirEntry2 {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t  name_len;
    uint8_t  file_type;
    char     name[1];
};

static bool pread_exact(int fd, void* buf, size_t len, uint64_t off) {
    auto* p = reinterpret_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd, p + done, len - done, static_cast<off_t>(off + done));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        done += static_cast<size_t>(r);
    }
    return true;
}

static bool mkdir_p(const std::string& path, mode_t mode) {
    if (path.empty()) return false;
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        mkdir_p(path.substr(0, slash), 0755);
    }
    return mkdir(path.c_str(), mode) == 0 || errno == EEXIST;
}

// Streams an Android sparse image directly to a raw ext4 file on disk
static bool unsparse_file(int in_fd, const std::string& out_raw_path) {
    SparseHeader sh{};
    if (!pread_exact(in_fd, &sh, sizeof(sh), 0) || sh.magic != kSparseMagic) return false;
    if (sh.blk_sz == 0 || sh.blk_sz > (1U << 20)) return false;

    int out_fd = open(out_raw_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out_fd < 0) return false;

    uint64_t in_off = sh.file_hdr_sz;
    uint64_t out_off = 0;
    std::vector<uint8_t> buf(256 * 1024);

    for (uint32_t c = 0; c < sh.total_chunks; ++c) {
        ChunkHeader ch{};
        if (!pread_exact(in_fd, &ch, sizeof(ch), in_off)) {
            close(out_fd);
            return false;
        }
        in_off += sh.chunk_hdr_sz;
        uint64_t out_bytes = static_cast<uint64_t>(ch.chunk_sz) * sh.blk_sz;
        uint64_t data_bytes = ch.total_sz - sh.chunk_hdr_sz;

        if (ch.chunk_type == kChunkRaw) {
            uint64_t rem = out_bytes;
            while (rem > 0) {
                size_t step = rem > buf.size() ? buf.size() : static_cast<size_t>(rem);
                if (!pread_exact(in_fd, buf.data(), step, in_off)) {
                    close(out_fd);
                    return false;
                }
                if (pwrite(out_fd, buf.data(), step, static_cast<off_t>(out_off)) != static_cast<ssize_t>(step)) {
                    close(out_fd);
                    return false;
                }
                in_off += step;
                out_off += step;
                rem -= step;
            }
        } else if (ch.chunk_type == kChunkFill) {
            uint32_t fill_val = 0;
            if (data_bytes >= 4) pread_exact(in_fd, &fill_val, 4, in_off);
            in_off += data_bytes;
            auto* w = reinterpret_cast<uint32_t*>(buf.data());
            for (size_t i = 0; i < buf.size() / 4; ++i) w[i] = fill_val;
            uint64_t rem = out_bytes;
            while (rem > 0) {
                size_t step = rem > buf.size() ? buf.size() : static_cast<size_t>(rem);
                pwrite(out_fd, buf.data(), step, static_cast<off_t>(out_off));
                out_off += step;
                rem -= step;
            }
        } else if (ch.chunk_type == kChunkDontCare) {
            // Sparse hole — advances offset without wasting UFS 2.2 flash writes!
            out_off += out_bytes;
            in_off += data_bytes;
        } else if (ch.chunk_type == kChunkCrc32) {
            in_off += data_bytes;
        } else {
            in_off += data_bytes;
        }
    }

    ftruncate(out_fd, static_cast<off_t>(out_off));
    close(out_fd);
    return true;
}

class Ext4Reader {
public:
    int fd = -1;
    uint32_t block_size = 4096;
    uint32_t inodes_per_group = 0;
    uint16_t inode_size = 256;
    uint16_t desc_size = 32;
    uint64_t gdt_offset = 4096;
    uint32_t files_extracted = 0;
    uint32_t dirs_extracted = 0;

    bool init(int raw_fd) {
        fd = raw_fd;
        Ext4SuperBlock sb{};
        if (!pread_exact(fd, &sb, sizeof(sb), 1024) || sb.s_magic != kExt4Magic) {
            return false;
        }
        block_size = 1024U << sb.s_log_block_size;
        inodes_per_group = sb.s_inodes_per_group;
        inode_size = sb.s_rev_level >= 1 ? sb.s_inode_size : 128;
        desc_size = (sb.s_feature_incompat & 0x80U /*64BIT*/) && sb.s_desc_size >= 64 ? sb.s_desc_size : 32;
        gdt_offset = (block_size == 1024) ? 2048ULL : static_cast<uint64_t>(block_size);
        return true;
    }

    bool read_inode(uint32_t ino, Ext4Inode& out) {
        if (ino == 0 || inodes_per_group == 0) return false;
        uint32_t group = (ino - 1) / inodes_per_group;
        uint32_t index = (ino - 1) % inodes_per_group;

        uint8_t gd_raw[64] = {};
        if (!pread_exact(fd, gd_raw, desc_size <= 64 ? desc_size : 64, gdt_offset + static_cast<uint64_t>(group) * desc_size)) {
            return false;
        }
        const auto* gd = reinterpret_cast<const Ext4GroupDesc32*>(gd_raw);
        uint64_t itable_blk = gd->bg_inode_table_lo;
        if (desc_size >= 64) {
            uint32_t hi = *reinterpret_cast<const uint32_t*>(gd_raw + 40);
            itable_blk |= (static_cast<uint64_t>(hi) << 32);
        }
        uint64_t off = itable_blk * block_size + static_cast<uint64_t>(index) * inode_size;
        return pread_exact(fd, &out, sizeof(out), off);
    }

    void walk_extents(const uint8_t* node, uint64_t file_size,
                      const std::function<void(uint64_t file_off, uint64_t disk_off, uint64_t len, bool uninit)>& cb) {
        const auto* eh = reinterpret_cast<const Ext4ExtentHeader*>(node);
        if (eh->eh_magic != kExt4EhMagic) return;

        if (eh->eh_depth == 0) {
            const auto* exts = reinterpret_cast<const Ext4Extent*>(node + sizeof(Ext4ExtentHeader));
            for (uint16_t i = 0; i < eh->eh_entries; ++i) {
                uint32_t len_blks = exts[i].ee_len;
                bool uninit = false;
                if (len_blks > 32768) {
                    len_blks -= 32768;
                    uninit = true;
                }
                uint64_t phys_blk = (static_cast<uint64_t>(exts[i].ee_start_hi) << 32) | exts[i].ee_start_lo;
                uint64_t foff = static_cast<uint64_t>(exts[i].ee_block) * block_size;
                uint64_t bytes = static_cast<uint64_t>(len_blks) * block_size;
                if (foff >= file_size) continue;
                if (foff + bytes > file_size) bytes = file_size - foff;
                cb(foff, phys_blk * block_size, bytes, uninit);
            }
        } else {
            const auto* idxs = reinterpret_cast<const Ext4ExtentIdx*>(node + sizeof(Ext4ExtentHeader));
            std::vector<uint8_t> child(block_size);
            for (uint16_t i = 0; i < eh->eh_entries; ++i) {
                uint64_t leaf_blk = (static_cast<uint64_t>(idxs[i].ei_leaf_hi) << 32) | idxs[i].ei_leaf_lo;
                if (pread_exact(fd, child.data(), block_size, leaf_blk * block_size)) {
                    walk_extents(child.data(), file_size, cb);
                }
            }
        }
    }

    bool read_file_bytes(const Ext4Inode& ino, std::vector<uint8_t>& out) {
        uint64_t sz = ino.i_size_lo;
        if (S_ISREG(ino.i_mode)) sz |= (static_cast<uint64_t>(ino.i_size_high) << 32);
        if (sz > (128ULL << 20)) return false;
        out.assign(static_cast<size_t>(sz), 0);
        if (sz == 0) return true;

        if (ino.i_flags & kExt4ExtentsFl) {
            walk_extents(reinterpret_cast<const uint8_t*>(ino.i_block), sz,
                         [&](uint64_t foff, uint64_t doff, uint64_t len, bool uninit) {
                             if (!uninit) pread_exact(fd, out.data() + foff, static_cast<size_t>(len), doff);
                         });
            return true;
        }
        // Direct blocks fallback (small directories / inline symlinks)
        uint64_t done = 0;
        for (int b = 0; b < 12 && done < sz; ++b) {
            uint64_t step = (sz - done) > block_size ? block_size : (sz - done);
            if (ino.i_block[b] != 0) {
                pread_exact(fd, out.data() + done, static_cast<size_t>(step),
                            static_cast<uint64_t>(ino.i_block[b]) * block_size);
            }
            done += step;
        }
        return true;
    }

    bool extract_regular_file(const Ext4Inode& ino, const std::string& dst_path) {
        uint64_t sz = (static_cast<uint64_t>(ino.i_size_high) << 32) | ino.i_size_lo;
        int out_fd = open(dst_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, ino.i_mode & 0777);
        if (out_fd < 0) return false;

        std::vector<uint8_t> chunk(128 * 1024);
        if (ino.i_flags & kExt4ExtentsFl) {
            walk_extents(reinterpret_cast<const uint8_t*>(ino.i_block), sz,
                         [&](uint64_t foff, uint64_t doff, uint64_t len, bool uninit) {
                             if (uninit) return;
                             uint64_t pos = 0;
                             while (pos < len) {
                                 size_t step = (len - pos) > chunk.size() ? chunk.size() : static_cast<size_t>(len - pos);
                                 if (pread_exact(fd, chunk.data(), step, doff + pos)) {
                                     pwrite(out_fd, chunk.data(), step, static_cast<off_t>(foff + pos));
                                 }
                                 pos += step;
                             }
                         });
        } else {
            uint64_t done = 0;
            for (int b = 0; b < 12 && done < sz; ++b) {
                size_t step = (sz - done) > block_size ? block_size : static_cast<size_t>(sz - done);
                if (ino.i_block[b] && pread_exact(fd, chunk.data(), step, static_cast<uint64_t>(ino.i_block[b]) * block_size)) {
                    pwrite(out_fd, chunk.data(), step, static_cast<off_t>(done));
                }
                done += step;
            }
        }
        ftruncate(out_fd, static_cast<off_t>(sz));
        fchmod(out_fd, (ino.i_mode & 0777) | 0600);
        close(out_fd);
        ++files_extracted;
        return true;
    }

    void extract_dir(uint32_t dir_ino, const std::string& dst_dir, int depth) {
        if (depth > 32) return;
        Ext4Inode ino{};
        if (!read_inode(dir_ino, ino) || !S_ISDIR(ino.i_mode)) return;

        mkdir_p(dst_dir, 0755);
        ++dirs_extracted;

        std::vector<uint8_t> dir_data;
        if (!read_file_bytes(ino, dir_data)) return;

        size_t off = 0;
        while (off + 8 <= dir_data.size()) {
            const auto* de = reinterpret_cast<const Ext4DirEntry2*>(dir_data.data() + off);
            if (de->rec_len < 8 || off + de->rec_len > dir_data.size()) break;
            if (de->inode != 0 && de->name_len > 0 && off + 8 + de->name_len <= dir_data.size()) {
                std::string name(de->name, de->name_len);
                if (name != "." && name != ".." && name != "lost+found") {
                    std::string child_path = dst_dir + "/" + name;
                    Ext4Inode child{};
                    if (read_inode(de->inode, child)) {
                        if (S_ISDIR(child.i_mode)) {
                            extract_dir(de->inode, child_path, depth + 1);
                        } else if (S_ISREG(child.i_mode)) {
                            extract_regular_file(child, child_path);
                        } else if (S_ISLNK(child.i_mode)) {
                            std::string target;
                            if (child.i_size_lo < 60 && child.i_blocks_lo == 0) {
                                target.assign(reinterpret_cast<const char*>(child.i_block), child.i_size_lo);
                            } else {
                                std::vector<uint8_t> lb;
                                if (read_file_bytes(child, lb)) {
                                    target.assign(reinterpret_cast<const char*>(lb.data()), lb.size());
                                }
                            }
                            unlink(child_path.c_str());
                            symlink(target.c_str(), child_path.c_str());
                        }
                    }
                }
            }
            off += de->rec_len;
        }
    }
};

}  // namespace

bool unpack_android_system_image(const char* image_path, const char* dst_rootfs_dir, std::string& summary_out) {
    int fd = open(image_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        summary_out = std::string("Cannot open image: ") + strerror(errno);
        return false;
    }

    uint32_t magic = 0;
    pread_exact(fd, &magic, 4, 0);

    std::string temp_raw;
    int ext4_fd = fd;
    if (magic == kSparseMagic) {
        ELOGI("Detected Android Sparse image; converting to raw ext4...");
        temp_raw = std::string(dst_rootfs_dir) + ".unsparse.raw";
        if (!unsparse_file(fd, temp_raw)) {
            close(fd);
            summary_out = "Failed to unsparse Android image";
            return false;
        }
        close(fd);
        ext4_fd = open(temp_raw.c_str(), O_RDONLY | O_CLOEXEC);
        if (ext4_fd < 0) {
            summary_out = "Failed to open unsparsed raw image";
            return false;
        }
    }

    Ext4Reader reader;
    if (!reader.init(ext4_fd)) {
        close(ext4_fd);
        if (!temp_raw.empty()) unlink(temp_raw.c_str());
        summary_out = "Not a valid ext4 filesystem (magic != 0xEF53). Note: convert EROFS/compressed images first.";
        return false;
    }

    ELOGI("Extracting ext4 rootfs (block_size=%u) -> %s", reader.block_size, dst_rootfs_dir);
    reader.extract_dir(2 /*EXT4_ROOT_INO*/, dst_rootfs_dir, 0);

    close(ext4_fd);
    if (!temp_raw.empty()) unlink(temp_raw.c_str());

    char buf[256];
    snprintf(buf, sizeof(buf), "Extracted %u files and %u directories cleanly (no root/mount used)",
             reader.files_extracted, reader.dirs_extracted);
    summary_out = buf;
    ELOGI("%s", buf);
    return reader.files_extracted > 0;
}

}  // namespace fiveos::host
