#include "micros/fat32.h"

static void f32_zero(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static uint16_t f32_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t f32_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void f32_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void f32_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static char f32_upper(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static char f32_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static bool f32_is_pow2_spc(uint8_t v)
{
    return v == 1U || v == 2U || v == 4U || v == 8U || v == 16U || v == 32U || v == 64U;
}

bool micros_fat32_parse_bpb(
    const uint8_t sec0[MICROS_FAT32_SECTOR_SIZE],
    uint64_t device_sectors,
    struct micros_fat32_bpb *out
)
{
    if (sec0 == NULL || out == NULL) {
        return false;
    }
    f32_zero(out, sizeof(*out));
    if (sec0[510U] != 0x55U || sec0[511U] != 0xaaU) {
        return false;
    }
    if (sec0[0] != 0xebU && sec0[0] != 0xe9U) {
        return false;
    }
    uint16_t byts_per_sec = f32_r16(sec0 + 11U);
    uint8_t spc = sec0[13U];
    uint16_t rsvd = f32_r16(sec0 + 14U);
    uint8_t num_fats = sec0[16U];
    uint16_t root_ent_cnt = f32_r16(sec0 + 17U);
    uint16_t tot_sec16 = f32_r16(sec0 + 19U);
    uint16_t fat_sz16 = f32_r16(sec0 + 22U);
    uint32_t tot_sec32 = f32_r32(sec0 + 32U);
    uint32_t fat_sz32 = f32_r32(sec0 + 36U);
    uint16_t fs_ver = f32_r16(sec0 + 42U);
    uint32_t root_clus = f32_r32(sec0 + 44U) & MICROS_FAT32_CLUSTER_MASK;
    uint16_t fsinfo_sec = f32_r16(sec0 + 48U);
    uint16_t bk_boot = f32_r16(sec0 + 50U);

    if (
        byts_per_sec != MICROS_FAT32_SECTOR_SIZE
        || !f32_is_pow2_spc(spc)
        || rsvd == 0U
        || (num_fats != 1U && num_fats != 2U)
        || root_ent_cnt != 0U
        || tot_sec16 != 0U
        || fat_sz16 != 0U
        || fs_ver != 0U
        || tot_sec32 < MICROS_FAT32_MIN_SECTORS
        || (uint64_t)tot_sec32 > device_sectors
        || fat_sz32 == 0U
    ) {
        return false;
    }
    uint64_t fats_total = (uint64_t)num_fats * (uint64_t)fat_sz32;
    uint64_t first_data = (uint64_t)rsvd + fats_total;
    if (first_data >= (uint64_t)tot_sec32) {
        return false;
    }
    uint64_t data_secs = (uint64_t)tot_sec32 - first_data;
    uint64_t data_clus = data_secs / (uint64_t)spc;
    uint64_t max_fat_entries = ((uint64_t)fat_sz32 * (MICROS_FAT32_SECTOR_SIZE / 4U));

    if (data_clus < 2U || data_clus > UINT64_C(0x0ffffff4)) {
        return false;
    }
    if (max_fat_entries < data_clus + 2U) {
        data_clus = max_fat_entries > 2U ? (max_fat_entries - 2U) : 0U;
    }
    if (data_clus < 2U || root_clus < 2U || root_clus >= (uint32_t)(data_clus + 2U)) {
        return false;
    }
    if (fsinfo_sec >= rsvd) {
        fsinfo_sec = 0U;
    }
    if (bk_boot >= rsvd) {
        bk_boot = 0U;
    }

    out->bytes_per_sector = byts_per_sec;
    out->sectors_per_cluster = spc;
    out->reserved_sectors = rsvd;
    out->num_fats = num_fats;
    out->total_sectors = tot_sec32;
    out->fat_sectors = fat_sz32;
    out->root_cluster = root_clus;
    out->fsinfo_sector = fsinfo_sec;
    out->backup_boot_sector = bk_boot;
    out->first_data_sector = (uint32_t)first_data;
    out->data_clusters = (uint32_t)data_clus;
    out->cluster_bytes = (uint32_t)spc * MICROS_FAT32_SECTOR_SIZE;
    out->volume_id = f32_r32(sec0 + 67U);
    for (size_t i = 0U; i < 11U; ++i) {
        out->volume_label[i] = (char)sec0[71U + i];
    }
    out->volume_label[11U] = '\0';
    return true;
}

bool micros_fat32_parse_fsinfo(
    const uint8_t sec[MICROS_FAT32_SECTOR_SIZE],
    struct micros_fat32_fsinfo *out
)
{
    if (sec == NULL || out == NULL) {
        return false;
    }
    if (
        f32_r32(sec + 0U) != MICROS_FAT32_FSI_LEAD_SIG
        || f32_r32(sec + 484U) != MICROS_FAT32_FSI_STRUC_SIG
        || f32_r32(sec + 508U) != MICROS_FAT32_FSI_TRAIL_SIG
    ) {
        return false;
    }
    out->free_count = f32_r32(sec + 488U);
    out->next_free = f32_r32(sec + 492U);
    return true;
}

void micros_fat32_build_fsinfo(
    uint8_t sec[MICROS_FAT32_SECTOR_SIZE],
    uint32_t free_count,
    uint32_t next_free
)
{
    f32_zero(sec, MICROS_FAT32_SECTOR_SIZE);
    f32_w32(sec + 0U, MICROS_FAT32_FSI_LEAD_SIG);
    f32_w32(sec + 484U, MICROS_FAT32_FSI_STRUC_SIG);
    f32_w32(sec + 488U, free_count);
    f32_w32(sec + 492U, next_free);
    f32_w32(sec + 508U, MICROS_FAT32_FSI_TRAIL_SIG);
}

uint64_t micros_fat32_cluster_to_lba(const struct micros_fat32_bpb *bpb, uint32_t cluster)
{
    return (uint64_t)bpb->first_data_sector
        + (uint64_t)(cluster - 2U) * (uint64_t)bpb->sectors_per_cluster;
}

bool micros_fat32_cluster_is_valid(const struct micros_fat32_bpb *bpb, uint32_t cluster)
{
    return bpb != NULL && cluster >= 2U && cluster < bpb->data_clusters + 2U;
}

uint8_t micros_fat32_lfn_checksum(const uint8_t short11[11])
{
    uint8_t sum = 0U;

    for (size_t i = 0U; i < 11U; ++i) {
        sum = (uint8_t)(((sum & 1U) != 0U ? 0x80U : 0U) + (sum >> 1) + short11[i]);
    }
    return sum;
}

static bool f32_char_illegal(unsigned char c)
{
    if (c < 0x20U || c >= 0x7fU) {
        return true;
    }
    switch (c) {
    case '"': case '*': case '/': case ':': case '<': case '>': case '?': case '\\': case '|':
        return true;
    default:
        return false;
    }
}

static bool f32_char_valid_83(unsigned char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '(': case ')':
    case '-': case '@': case '^': case '_': case '`': case '{': case '}': case '~':
        return true;
    default:
        return false;
    }
}

bool micros_fat32_name_is_valid(const char *name, size_t len)
{
    if (name == NULL || len == 0U || len > 255U) {
        return false;
    }
    if ((len == 1U && name[0] == '.') || (len == 2U && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    if (name[len - 1U] == ' ' || name[len - 1U] == '.') {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (f32_char_illegal((unsigned char)name[i])) {
            return false;
        }
    }
    return true;
}

bool micros_fat32_name_eq_ci(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if (f32_upper(a[i]) != f32_upper(b[i])) {
            return false;
        }
    }
    return true;
}

bool micros_fat32_try_exact_83(const char *name, size_t len, uint8_t short11[11])
{
    size_t dot = len;
    size_t base_len;
    size_t ext_len;

    if (!micros_fat32_name_is_valid(name, len)) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (name[i] == '.') {
            if (dot != len) {
                return false; /* Multiple dots -> needs LFN */
            }
            dot = i;
        }
    }
    base_len = dot;
    ext_len = dot < len ? (len - dot - 1U) : 0U;
    if (base_len == 0U || base_len > 8U || ext_len > 3U) {
        return false;
    }
    for (size_t i = 0U; i < 11U; ++i) {
        short11[i] = (uint8_t)' ';
    }
    for (size_t i = 0U; i < base_len; ++i) {
        if (!f32_char_valid_83((unsigned char)name[i])) {
            return false; /* Lowercase or non-8.3 char -> use LFN to preserve exact case */
        }
        short11[i] = (uint8_t)name[i];
    }
    for (size_t i = 0U; i < ext_len; ++i) {
        char c = name[dot + 1U + i];

        if (!f32_char_valid_83((unsigned char)c)) {
            return false;
        }
        short11[8U + i] = (uint8_t)c;
    }
    return true;
}

void micros_fat32_make_short_alias(
    const char *name,
    size_t len,
    uint32_t tail,
    uint8_t short11[11]
)
{
    size_t last_dot = len;
    char base[8];
    size_t base_len = 0U;
    char ext[3];
    size_t ext_len = 0U;
    char tbuf[12];
    size_t tlen = 0U;

    for (size_t i = 0U; i < 11U; ++i) {
        short11[i] = (uint8_t)' ';
    }
    for (size_t i = len; i > 0U; --i) {
        if (name[i - 1U] == '.') {
            if (i - 1U > 0U) {
                last_dot = i - 1U;
            }
            break;
        }
    }
    for (size_t i = 0U; i < last_dot && base_len < 8U; ++i) {
        char u = f32_upper(name[i]);

        if (u == ' ' || u == '.') {
            continue;
        }
        base[base_len++] = f32_char_valid_83((unsigned char)u) ? u : '_';
    }
    if (base_len == 0U) {
        base[0] = 'F';
        base_len = 1U;
    }
    if (last_dot < len) {
        for (size_t i = last_dot + 1U; i < len && ext_len < 3U; ++i) {
            char u = f32_upper(name[i]);

            if (u == ' ' || u == '.') {
                continue;
            }
            ext[ext_len++] = f32_char_valid_83((unsigned char)u) ? u : '_';
        }
    }

    if (tail == 0U) {
        tail = 1U;
    }
    uint32_t v = tail;
    char rev[10];
    size_t rn = 0U;
    while (v != 0U && rn < sizeof(rev)) {
        rev[rn++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    tbuf[tlen++] = '~';
    while (rn > 0U && tlen < 8U) {
        tbuf[tlen++] = rev[--rn];
    }

    size_t keep = base_len;
    if (keep + tlen > 8U) {
        keep = 8U - tlen;
    }
    for (size_t i = 0U; i < keep; ++i) {
        short11[i] = (uint8_t)base[i];
    }
    for (size_t i = 0U; i < tlen; ++i) {
        short11[keep + i] = (uint8_t)tbuf[i];
    }
    for (size_t i = 0U; i < ext_len; ++i) {
        short11[8U + i] = (uint8_t)ext[i];
    }
}

size_t micros_fat32_decode_short_name(
    const uint8_t short11[11],
    uint8_t nt_res,
    char *out,
    size_t out_cap
)
{
    size_t base_end = 8U;
    size_t ext_end = 3U;
    size_t pos = 0U;
    bool lower_base = (nt_res & UINT8_C(0x08)) != 0U;
    bool lower_ext = (nt_res & UINT8_C(0x10)) != 0U;

    if (out == NULL || out_cap == 0U) {
        return 0U;
    }
    while (base_end > 0U && short11[base_end - 1U] == (uint8_t)' ') {
        --base_end;
    }
    while (ext_end > 0U && short11[8U + ext_end - 1U] == (uint8_t)' ') {
        --ext_end;
    }
    for (size_t i = 0U; i < base_end && pos + 1U < out_cap; ++i) {
        char c = (char)short11[i];
        out[pos++] = lower_base ? f32_lower(c) : c;
    }
    if (ext_end > 0U && pos + 1U < out_cap) {
        out[pos++] = '.';
        for (size_t i = 0U; i < ext_end && pos + 1U < out_cap; ++i) {
            char c = (char)short11[8U + i];
            out[pos++] = lower_ext ? f32_lower(c) : c;
        }
    }
    out[pos] = '\0';
    return pos;
}

static void f32_put_lfn_char(uint8_t entry[MICROS_FAT32_DIRENT_SIZE], size_t slot, uint16_t ch)
{
    size_t off;

    if (slot < 5U) {
        off = 1U + slot * 2U;
    } else if (slot < 11U) {
        off = 14U + (slot - 5U) * 2U;
    } else {
        off = 28U + (slot - 11U) * 2U;
    }
    f32_w16(entry + off, ch);
}

static uint16_t f32_get_lfn_char(const uint8_t entry[MICROS_FAT32_DIRENT_SIZE], size_t slot)
{
    size_t off;

    if (slot < 5U) {
        off = 1U + slot * 2U;
    } else if (slot < 11U) {
        off = 14U + (slot - 5U) * 2U;
    } else {
        off = 28U + (slot - 11U) * 2U;
    }
    return f32_r16(entry + off);
}

void micros_fat32_encode_lfn_entry(
    uint8_t entry[MICROS_FAT32_DIRENT_SIZE],
    uint8_t seq,
    bool is_last,
    uint8_t checksum,
    const char *name,
    size_t name_len
)
{
    size_t base_idx = (size_t)(seq - 1U) * MICROS_FAT32_LFN_CHARS_PER_ENTRY;

    f32_zero(entry, MICROS_FAT32_DIRENT_SIZE);
    entry[0U] = (uint8_t)(seq | (is_last ? 0x40U : 0x00U));
    entry[11U] = MICROS_FAT32_ATTR_LONG_NAME;
    entry[12U] = 0U;
    entry[13U] = checksum;
    entry[26U] = 0U;
    entry[27U] = 0U;

    for (size_t k = 0U; k < MICROS_FAT32_LFN_CHARS_PER_ENTRY; ++k) {
        size_t idx = base_idx + k;
        uint16_t ch;

        if (idx < name_len) {
            ch = (uint16_t)(unsigned char)name[idx];
        } else if (idx == name_len) {
            ch = 0x0000U;
        } else {
            ch = 0xffffU;
        }
        f32_put_lfn_char(entry, k, ch);
    }
}

int micros_fat32_decode_lfn_entry(
    const uint8_t entry[MICROS_FAT32_DIRENT_SIZE],
    char out_chunk[MICROS_FAT32_LFN_CHARS_PER_ENTRY]
)
{
    int count = 0;

    for (size_t k = 0U; k < MICROS_FAT32_LFN_CHARS_PER_ENTRY; ++k) {
        uint16_t ch = f32_get_lfn_char(entry, k);

        if (ch == 0x0000U || ch == 0xffffU) {
            return count;
        }
        if (ch < 0x20U || ch > 0x7eU || ch == (uint16_t)'/') {
            return -1;
        }
        out_chunk[count++] = (char)ch;
    }
    return count;
}

static bool f32_is_leap(uint32_t year)
{
    return (year % 4U == 0U) && ((year % 100U != 0U) || (year % 400U == 0U));
}

static uint32_t f32_days_in_month(uint32_t year, uint32_t month)
{
    static const uint8_t dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

    if (month == 2U && f32_is_leap(year)) {
        return 29U;
    }
    return dm[month - 1U];
}

void micros_fat32_unix_to_dos(int64_t epoch_sec, uint16_t *date_out, uint16_t *time_out)
{
    /* 1980-01-01 00:00:00 UTC = 315532800 */
    const int64_t k_dos_epoch = INT64_C(315532800);
    uint64_t secs;
    uint64_t days;
    uint32_t rem;
    uint32_t year = 1980U;
    uint32_t month = 1U;
    uint32_t day;
    uint32_t hour;
    uint32_t min;
    uint32_t sec2;

    if (epoch_sec <= k_dos_epoch) {
        if (date_out != NULL) {
            *date_out = (uint16_t)((0U << 9) | (1U << 5) | 1U);
        }
        if (time_out != NULL) {
            *time_out = 0U;
        }
        return;
    }
    secs = (uint64_t)(epoch_sec - k_dos_epoch);
    days = secs / 86400U;
    rem = (uint32_t)(secs % 86400U);
    hour = rem / 3600U;
    min = (rem % 3600U) / 60U;
    sec2 = (rem % 60U) / 2U;

    while (year < 2107U) {
        uint32_t yd = f32_is_leap(year) ? 366U : 365U;

        if (days < yd) {
            break;
        }
        days -= yd;
        ++year;
    }
    if (year >= 2107U && days >= 365U) {
        days = 364U;
    }
    while (month < 12U) {
        uint32_t md = f32_days_in_month(year, month);

        if (days < md) {
            break;
        }
        days -= md;
        ++month;
    }
    day = (uint32_t)days + 1U;
    if (date_out != NULL) {
        *date_out = (uint16_t)(((year - 1980U) << 9) | (month << 5) | day);
    }
    if (time_out != NULL) {
        *time_out = (uint16_t)((hour << 11) | (min << 5) | sec2);
    }
}

int64_t micros_fat32_dos_to_unix(uint16_t dos_date, uint16_t dos_time)
{
    uint32_t year = 1980U + ((uint32_t)(dos_date >> 9) & 0x7fU);
    uint32_t month = ((uint32_t)(dos_date >> 5) & 0x0fU);
    uint32_t day = (uint32_t)(dos_date & 0x1fU);
    uint32_t hour = ((uint32_t)(dos_time >> 11) & 0x1fU);
    uint32_t min = ((uint32_t)(dos_time >> 5) & 0x3fU);
    uint32_t sec = ((uint32_t)(dos_time & 0x1fU)) * 2U;
    uint64_t days = 0U;

    if (month < 1U || month > 12U || day < 1U || day > 31U) {
        return INT64_C(315532800);
    }
    for (uint32_t y = 1980U; y < year; ++y) {
        days += f32_is_leap(y) ? 366U : 365U;
    }
    for (uint32_t m = 1U; m < month; ++m) {
        days += f32_days_in_month(year, m);
    }
    days += (uint64_t)(day - 1U);
    return INT64_C(315532800) + (int64_t)(days * 86400U + hour * 3600U + min * 60U + sec);
}

bool micros_fat32_format(
    uint64_t total_sectors,
    uint8_t sectors_per_cluster,
    const char *label,
    uint32_t volume_id,
    micros_fat32_write_sector_fn write_sector,
    void *ctx,
    struct micros_fat32_bpb *bpb_out
)
{
    uint8_t sec[MICROS_FAT32_SECTOR_SIZE];
    uint16_t rsvd = 32U;
    uint8_t num_fats = 2U;
    uint8_t spc = sectors_per_cluster;

    if (
        write_sector == NULL
        || total_sectors < MICROS_FAT32_MIN_SECTORS
        || total_sectors > UINT32_MAX
    ) {
        return false;
    }
    if (spc == 0U) {
        if (total_sectors <= 131072U) {
            spc = 1U; /* <= 64 MiB: 512 B clusters */
        } else if (total_sectors <= 524288U) {
            spc = 4U;
        } else {
            spc = 8U;
        }
    }
    if (!f32_is_pow2_spc(spc)) {
        return false;
    }

    /* Solve fat_sz32 so fat_sz32 * 128 >= data_clusters + 2 where
     * data_clusters = (total_sectors - rsvd - num_fats * fat_sz32) / spc. */
    uint64_t avail = total_sectors - (uint64_t)rsvd;
    uint64_t denom = (uint64_t)spc * 128U + (uint64_t)num_fats;
    uint64_t fat_sz = (avail + (uint64_t)spc * 2U + denom - 1U) / denom;
    if (fat_sz == 0U) {
        fat_sz = 1U;
    }
    while (rsvd + num_fats * fat_sz < total_sectors) {
        uint64_t dclus = (total_sectors - rsvd - num_fats * fat_sz) / spc;
        if (fat_sz * 128U >= dclus + 2U) {
            break;
        }
        ++fat_sz;
    }
    uint64_t first_data = (uint64_t)rsvd + (uint64_t)num_fats * fat_sz;
    if (first_data >= total_sectors) {
        return false;
    }
    uint64_t data_clus = (total_sectors - first_data) / (uint64_t)spc;
    if (data_clus < 2U || data_clus > UINT64_C(0x0ffffff4)) {
        return false;
    }

    /* Build formatted 11-char volume label */
    uint8_t vlab[11];
    for (size_t i = 0U; i < 11U; ++i) {
        vlab[i] = (uint8_t)' ';
    }
    if (label != NULL && label[0] != '\0') {
        size_t pos = 0U;
        for (size_t i = 0U; label[i] != '\0' && pos < 11U; ++i) {
            char u = f32_upper(label[i]);
            if (u >= 0x20 && u <= 0x7e) {
                vlab[pos++] = (uint8_t)u;
            }
        }
    } else {
        static const char k_default[11] = "NO NAME    ";
        for (size_t i = 0U; i < 11U; ++i) {
            vlab[i] = (uint8_t)k_default[i];
        }
    }

    /* Zero reserved sectors first */
    f32_zero(sec, sizeof(sec));
    for (uint16_t s = 0U; s < rsvd; ++s) {
        if (!write_sector(ctx, s, sec)) {
            return false;
        }
    }

    /* Sector 0 (and Backup Boot Sector 6): BPB */
    f32_zero(sec, sizeof(sec));
    sec[0U] = 0xebU;
    sec[1U] = 0x58U;
    sec[2U] = 0x90U;
    static const char k_oem[8] = "MICROS  ";
    for (size_t i = 0U; i < 8U; ++i) {
        sec[3U + i] = (uint8_t)k_oem[i];
    }
    f32_w16(sec + 11U, MICROS_FAT32_SECTOR_SIZE);
    sec[13U] = spc;
    f32_w16(sec + 14U, rsvd);
    sec[16U] = num_fats;
    f32_w16(sec + 17U, 0U);
    f32_w16(sec + 19U, 0U);
    sec[21U] = 0xf8U;
    f32_w16(sec + 22U, 0U);
    f32_w16(sec + 24U, 63U);
    f32_w16(sec + 26U, 255U);
    f32_w32(sec + 28U, 0U);
    f32_w32(sec + 32U, (uint32_t)total_sectors);
    f32_w32(sec + 36U, (uint32_t)fat_sz);
    f32_w16(sec + 40U, 0U);
    f32_w16(sec + 42U, 0U);
    f32_w32(sec + 44U, 2U); /* root cluster */
    f32_w16(sec + 48U, 1U); /* FSInfo sector */
    f32_w16(sec + 50U, 6U); /* Backup boot sector */
    sec[64U] = 0x80U;
    sec[66U] = 0x29U;
    f32_w32(sec + 67U, volume_id != 0U ? volume_id : UINT32_C(0x4d494331));
    for (size_t i = 0U; i < 11U; ++i) {
        sec[71U + i] = vlab[i];
    }
    static const char k_fstype[8] = "FAT32   ";
    for (size_t i = 0U; i < 8U; ++i) {
        sec[82U + i] = (uint8_t)k_fstype[i];
    }
    sec[510U] = 0x55U;
    sec[511U] = 0xaaU;

    if (!write_sector(ctx, 0U, sec) || !write_sector(ctx, 6U, sec)) {
        return false;
    }
    if (bpb_out != NULL) {
        if (!micros_fat32_parse_bpb(sec, total_sectors, bpb_out)) {
            return false;
        }
    }

    /* Sector 1 (and backup Sector 7): FSInfo */
    micros_fat32_build_fsinfo(sec, (uint32_t)(data_clus - 1U), 3U);
    if (!write_sector(ctx, 1U, sec) || !write_sector(ctx, 7U, sec)) {
        return false;
    }

    /* FAT1 and FAT2: zero all sectors, initialize entries 0, 1, 2 */
    for (uint8_t f = 0U; f < num_fats; ++f) {
        uint64_t fbase = (uint64_t)rsvd + (uint64_t)f * fat_sz;

        f32_zero(sec, sizeof(sec));
        f32_w32(sec + 0U, UINT32_C(0x0ffffff8));
        f32_w32(sec + 4U, MICROS_FAT32_CLUSTER_EOC);
        f32_w32(sec + 8U, MICROS_FAT32_CLUSTER_EOC); /* Root dir cluster 2 */
        if (!write_sector(ctx, fbase, sec)) {
            return false;
        }
        f32_zero(sec, sizeof(sec));
        for (uint64_t s = 1U; s < fat_sz; ++s) {
            if (!write_sector(ctx, fbase + s, sec)) {
                return false;
            }
        }
    }

    /* Root directory cluster 2: zeroed (with optional volume label entry if explicit) */
    f32_zero(sec, sizeof(sec));
    if (label != NULL && label[0] != '\0') {
        for (size_t i = 0U; i < 11U; ++i) {
            sec[i] = vlab[i];
        }
        sec[11U] = MICROS_FAT32_ATTR_VOLUME_ID;
    }
    if (!write_sector(ctx, first_data, sec)) {
        return false;
    }
    f32_zero(sec, sizeof(sec));
    for (uint8_t s = 1U; s < spc; ++s) {
        if (!write_sector(ctx, first_data + s, sec)) {
            return false;
        }
    }
    return true;
}
