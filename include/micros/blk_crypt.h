#ifndef BLK_CRYPT_H
#define BLK_CRYPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    BLK_CRYPT_VERSION = 1,
    BLK_CRYPT_CIPHER_CHACHA20_POLY1305 = 1,
    BLK_CRYPT_KDF_PBKDF2_BLAKE2S = 1,
    BLK_CRYPT_BLOCK_SIZE = 4096,
    BLK_CRYPT_KEY_BYTES = 32,
    BLK_CRYPT_SALT_BYTES = 32,
    BLK_CRYPT_NONCE_BYTES = 12,
    BLK_CRYPT_TAG_BYTES = 16,
    BLK_CRYPT_UUID_BYTES = 16,
    BLK_CRYPT_MAC_BYTES = 32,
    BLK_CRYPT_KEYSLOTS = 2,
    BLK_CRYPT_DEFAULT_ITERS = 1024,
    BLK_CRYPT_MAX_ITERS = 65536,
    BLK_CRYPT_TAGS_PER_BLOCK = 128,
    BLK_CRYPT_MIN_BACKING_BLOCKS = 4,

    MICROS_VFS_LOOP_CAPACITY = 4,
    MICROS_VFS_CRYPT_CAPACITY = 4,
    MICROS_VFS_MFS_BLK_CAPACITY = 2,
    MICROS_VFS_BLK_NAME_MAX = 32,
    MICROS_VFS_BLK_PATH_MAX = 128,
    MICROS_VFS_BLK_PASS_MAX = 128,
};

#define BLK_CRYPT_MAGIC_0 ((uint8_t)'M')
#define BLK_CRYPT_MAGIC_1 ((uint8_t)'C')
#define BLK_CRYPT_MAGIC_2 ((uint8_t)'R')
#define BLK_CRYPT_MAGIC_3 ((uint8_t)'Y')
#define BLK_CRYPT_MAGIC_4 ((uint8_t)'P')
#define BLK_CRYPT_MAGIC_5 ((uint8_t)'T')
#define BLK_CRYPT_MAGIC_6 ((uint8_t)'1')
#define BLK_CRYPT_MAGIC_7 ((uint8_t)'\0')

enum blk_crypt_error {
    BLK_CRYPT_OK = 0,
    BLK_CRYPT_ERR_ARG = -1,
    BLK_CRYPT_ERR_FORMAT = -2,
    BLK_CRYPT_ERR_AUTH = -3,
    BLK_CRYPT_ERR_NO_SLOT = -4,
    BLK_CRYPT_ERR_LAST_SLOT = -5,
    BLK_CRYPT_ERR_RANGE = -6,
};

struct blk_crypt_keyslot {
    uint32_t state; /* 0 = disabled, 1 = active */
    uint32_t iterations;
    uint8_t salt[BLK_CRYPT_SALT_BYTES];
    uint8_t nonce[BLK_CRYPT_NONCE_BYTES];
    uint8_t reserved[4];
    uint8_t wrapped_key[BLK_CRYPT_KEY_BYTES];
    uint8_t wrap_tag[BLK_CRYPT_TAG_BYTES];
};

_Static_assert(sizeof(struct blk_crypt_keyslot) == 104, "keyslot size must be 104 bytes");

struct blk_crypt_header {
    uint32_t version;
    uint32_t cipher_id;
    uint32_t kdf_id;
    uint32_t block_size;
    uint64_t backing_blocks;
    uint64_t tag_blocks;
    uint64_t data_blocks;
    uint8_t uuid[BLK_CRYPT_UUID_BYTES];
    struct blk_crypt_keyslot slots[BLK_CRYPT_KEYSLOTS];
    uint8_t header_mac[BLK_CRYPT_MAC_BYTES];
};

struct blk_crypt_tag_entry {
    uint8_t tag[BLK_CRYPT_TAG_BYTES];
    uint64_t counter;
    uint64_t reserved;
};

_Static_assert(sizeof(struct blk_crypt_tag_entry) == 32, "tag entry size must be 32 bytes");

/* VFS BLKCTL protocol (MICROS_VFS_MESSAGE_BLKCTL = 0x00040035) */
enum micros_blkctl_op {
    MICROS_BLKCTL_LOOP_ATTACH = 1,
    MICROS_BLKCTL_LOOP_DETACH = 2,
    MICROS_BLKCTL_LOOP_FIND = 3,
    MICROS_BLKCTL_LOOP_STATUS = 4,
    MICROS_BLKCTL_CRYPT_OPEN = 5,
    MICROS_BLKCTL_CRYPT_CLOSE = 6,
    MICROS_BLKCTL_CRYPT_STATUS = 7,
    MICROS_BLKCTL_RESCAN = 8,
};

#define MICROS_BLKCTL_FLAG_RDONLY UINT32_C(0x00000001)
#define MICROS_BLKCTL_FLAG_MOUNTED UINT32_C(0x00000002)
#define MICROS_BLKCTL_FLAG_ACTIVE UINT32_C(0x00000004)
#define MICROS_BLKCTL_LOOP_AUTO UINT32_C(0xffffffff)

struct micros_blkctl_wire {
    uint32_t op;
    uint32_t flags;
    uint32_t index;
    uint32_t pass_len;
    uint32_t name_len;
    uint32_t path_len;
    uint64_t size_bytes;
    uint64_t data_blocks;
    uint64_t tag_blocks;
    uint64_t reads;
    uint64_t writes;
    uint64_t auth_failures;
    uint32_t cipher_id;
    uint32_t sector_size;
    char name[MICROS_VFS_BLK_NAME_MAX];
    char path[MICROS_VFS_BLK_PATH_MAX];
    uint8_t passphrase[MICROS_VFS_BLK_PASS_MAX];
};

_Static_assert(sizeof(struct micros_blkctl_wire) == 368, "blkctl wire struct size must be fixed");

void blk_crypt_zeroize(void *ptr, size_t len);
bool blk_crypt_ct_eq(const uint8_t *a, const uint8_t *b, size_t len);

void blk_crypt_blake2s(
    uint8_t *out,
    size_t out_len,
    const uint8_t *key,
    size_t key_len,
    const uint8_t *in,
    size_t in_len
);

void blk_crypt_pbkdf2_blake2s(
    const uint8_t *pass,
    size_t pass_len,
    const uint8_t *salt,
    size_t salt_len,
    uint32_t iterations,
    uint8_t out_key[BLK_CRYPT_KEY_BYTES]
);

void blk_crypt_aead_seal(
    const uint8_t key[BLK_CRYPT_KEY_BYTES],
    const uint8_t nonce[BLK_CRYPT_NONCE_BYTES],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t len,
    uint8_t *ct,
    uint8_t tag[BLK_CRYPT_TAG_BYTES]
);

bool blk_crypt_aead_open(
    const uint8_t key[BLK_CRYPT_KEY_BYTES],
    const uint8_t nonce[BLK_CRYPT_NONCE_BYTES],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t len,
    const uint8_t tag[BLK_CRYPT_TAG_BYTES],
    uint8_t *pt
);

bool blk_crypt_calc_geometry(
    uint64_t backing_blocks,
    uint64_t *tag_blocks_out,
    uint64_t *data_blocks_out
);

enum blk_crypt_error blk_crypt_format_header(
    uint64_t backing_blocks,
    uint32_t iterations,
    const uint8_t uuid[BLK_CRYPT_UUID_BYTES],
    const uint8_t master_key[BLK_CRYPT_KEY_BYTES],
    const uint8_t salt[BLK_CRYPT_SALT_BYTES],
    const uint8_t nonce[BLK_CRYPT_NONCE_BYTES],
    const uint8_t *passphrase,
    size_t pass_len,
    uint8_t header_block_out[BLK_CRYPT_BLOCK_SIZE]
);

enum blk_crypt_error blk_crypt_parse_header(
    const uint8_t header_block[BLK_CRYPT_BLOCK_SIZE],
    struct blk_crypt_header *hdr_out
);

enum blk_crypt_error blk_crypt_encode_header(
    const struct blk_crypt_header *hdr,
    const uint8_t master_key[BLK_CRYPT_KEY_BYTES],
    uint8_t header_block_out[BLK_CRYPT_BLOCK_SIZE]
);

enum blk_crypt_error blk_crypt_unlock_passphrase(
    const uint8_t header_block[BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *passphrase,
    size_t pass_len,
    struct blk_crypt_header *hdr_out,
    uint8_t master_key_out[BLK_CRYPT_KEY_BYTES],
    uint32_t *slot_out
);

enum blk_crypt_error blk_crypt_add_keyslot(
    uint8_t header_block[BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *existing_pass,
    size_t existing_len,
    const uint8_t *new_pass,
    size_t new_len,
    uint32_t new_iterations,
    const uint8_t new_salt[BLK_CRYPT_SALT_BYTES],
    const uint8_t new_nonce[BLK_CRYPT_NONCE_BYTES],
    uint32_t *new_slot_out
);

enum blk_crypt_error blk_crypt_kill_keyslot(
    uint8_t header_block[BLK_CRYPT_BLOCK_SIZE],
    const uint8_t *existing_pass,
    size_t existing_len,
    uint32_t kill_slot
);

void blk_crypt_encode_tag_entry(
    const struct blk_crypt_tag_entry *entry,
    uint8_t out[32]
);

void blk_crypt_decode_tag_entry(
    const uint8_t in[32],
    struct blk_crypt_tag_entry *entry_out
);

enum blk_crypt_error blk_crypt_encrypt_block(
    const uint8_t master_key[BLK_CRYPT_KEY_BYTES],
    const uint8_t uuid[BLK_CRYPT_UUID_BYTES],
    uint64_t block_index,
    uint64_t new_counter,
    const uint8_t pt[BLK_CRYPT_BLOCK_SIZE],
    uint8_t ct[BLK_CRYPT_BLOCK_SIZE],
    struct blk_crypt_tag_entry *tag_out
);

enum blk_crypt_error blk_crypt_decrypt_block(
    const uint8_t master_key[BLK_CRYPT_KEY_BYTES],
    const uint8_t uuid[BLK_CRYPT_UUID_BYTES],
    uint64_t block_index,
    const struct blk_crypt_tag_entry *tag_in,
    const uint8_t ct[BLK_CRYPT_BLOCK_SIZE],
    uint8_t pt[BLK_CRYPT_BLOCK_SIZE]
);

void micros_mcrypt_zeroize(void *ptr, size_t len);
int micros_mcrypt_format_block(
    uint64_t backing_blocks,
    uint32_t iterations,
    const uint8_t uuid[16],
    const uint8_t master_key[32],
    const uint8_t salt[32],
    const uint8_t nonce[12],
    const uint8_t *pass,
    size_t pass_len,
    uint8_t header_block_out[4096],
    uint64_t *data_blocks_out
);
int micros_mcrypt_inspect_block(
    const uint8_t header_block[4096],
    uint32_t *version_out,
    uint32_t *sector_size_out,
    uint64_t *backing_blocks_out,
    uint64_t *tag_blocks_out,
    uint64_t *data_blocks_out,
    uint8_t uuid_out[16],
    uint32_t slot_state_out[2],
    uint32_t slot_iters_out[2]
);
int micros_mcrypt_add_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    const uint8_t *new_pass,
    size_t new_len,
    uint32_t new_iterations,
    const uint8_t new_salt[32],
    const uint8_t new_nonce[12],
    uint32_t *new_slot_out
);
int micros_mcrypt_kill_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    uint32_t kill_slot
);

#endif
