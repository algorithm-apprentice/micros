#include "lib/posix/posix_iconv_core.h"

#include "lib/posix/posix_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static char ic_upper(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static bool ic_str_eq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool ic_parse_encoding(
    const char *raw,
    bool allow_suffix,
    enum micros_iconv_encoding *enc_out,
    uint32_t *flags_out
)
{
    char norm[32];
    size_t n = 0;
    const char *p = raw;
    uint32_t flags = 0;

    if (raw == NULL || raw[0] == '\0') {
        return false;
    }
    while (*p != '\0') {
        if (p[0] == '/' && p[1] == '/') {
            if (!allow_suffix) {
                return false;
            }
            p += 2;
            char suf[16];
            size_t sn = 0;

            while (*p != '\0' && !(p[0] == '/' && p[1] == '/')) {
                if (sn + 1U < sizeof(suf)) {
                    suf[sn++] = ic_upper(*p);
                }
                ++p;
            }
            suf[sn] = '\0';
            if (ic_str_eq(suf, "IGNORE")) {
                flags |= MICROS_ICONV_FLAG_IGNORE;
            } else if (ic_str_eq(suf, "TRANSLIT")) {
                flags |= MICROS_ICONV_FLAG_TRANSLIT;
            } else {
                return false;
            }
            continue;
        }
        if (*p == '-' || *p == '_' || *p == ' ' || *p == '.') {
            ++p;
            continue;
        }
        if (n + 1U >= sizeof(norm)) {
            return false;
        }
        norm[n++] = ic_upper(*p);
        ++p;
    }
    norm[n] = '\0';
    *flags_out = flags;

    if (ic_str_eq(norm, "UTF8")) {
        *enc_out = MICROS_ICONV_ENC_UTF8;
        return true;
    }
    if (
        ic_str_eq(norm, "ASCII")
        || ic_str_eq(norm, "USASCII")
        || ic_str_eq(norm, "ANSIX341968")
        || ic_str_eq(norm, "ISO646US")
        || ic_str_eq(norm, "646")
        || ic_str_eq(norm, "C")
        || ic_str_eq(norm, "POSIX")
    ) {
        *enc_out = MICROS_ICONV_ENC_ASCII;
        return true;
    }
    if (
        ic_str_eq(norm, "ISO88591")
        || ic_str_eq(norm, "LATIN1")
        || ic_str_eq(norm, "L1")
        || ic_str_eq(norm, "CP819")
        || ic_str_eq(norm, "ISOIR100")
    ) {
        *enc_out = MICROS_ICONV_ENC_ISO8859_1;
        return true;
    }
    if (ic_str_eq(norm, "ISO885915") || ic_str_eq(norm, "LATIN9") || ic_str_eq(norm, "L9")) {
        *enc_out = MICROS_ICONV_ENC_ISO8859_15;
        return true;
    }
    if (ic_str_eq(norm, "UTF16")) {
        *enc_out = MICROS_ICONV_ENC_UTF16;
        return true;
    }
    if (ic_str_eq(norm, "UTF16BE")) {
        *enc_out = MICROS_ICONV_ENC_UTF16BE;
        return true;
    }
    if (ic_str_eq(norm, "UTF16LE")) {
        *enc_out = MICROS_ICONV_ENC_UTF16LE;
        return true;
    }
    if (ic_str_eq(norm, "UTF32") || ic_str_eq(norm, "UCS4")) {
        *enc_out = MICROS_ICONV_ENC_UTF32;
        return true;
    }
    if (ic_str_eq(norm, "UTF32BE") || ic_str_eq(norm, "UCS4BE")) {
        *enc_out = MICROS_ICONV_ENC_UTF32BE;
        return true;
    }
    if (ic_str_eq(norm, "UTF32LE") || ic_str_eq(norm, "UCS4LE")) {
        *enc_out = MICROS_ICONV_ENC_UTF32LE;
        return true;
    }
    if (ic_str_eq(norm, "UCS2")) {
        *enc_out = MICROS_ICONV_ENC_UCS2;
        return true;
    }
    if (ic_str_eq(norm, "UCS2BE")) {
        *enc_out = MICROS_ICONV_ENC_UCS2BE;
        return true;
    }
    if (ic_str_eq(norm, "UCS2LE")) {
        *enc_out = MICROS_ICONV_ENC_UCS2LE;
        return true;
    }
    return false;
}

int micros_iconv_open_core(
    const char *tocode,
    const char *fromcode,
    struct micros_iconv_state *out
)
{
    enum micros_iconv_encoding from_enc = MICROS_ICONV_ENC_NONE;
    enum micros_iconv_encoding to_enc = MICROS_ICONV_ENC_NONE;
    uint32_t from_flags = 0;
    uint32_t to_flags = 0;

    if (out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (
        !ic_parse_encoding(fromcode, false, &from_enc, &from_flags)
        || !ic_parse_encoding(tocode, true, &to_enc, &to_flags)
    ) {
        return MICROS_POSIX_EINVAL;
    }
    *out = (struct micros_iconv_state){
        .from_enc = from_enc,
        .to_enc = to_enc,
        .flags = to_flags,
        .in_bom_state = MICROS_ICONV_BOM_UNDECIDED,
        .out_bom_emitted = false,
    };
    return 0;
}

static uint32_t ic_latin9_to_cp(uint8_t b)
{
    switch (b) {
    case 0xA4U: return 0x20ACU;
    case 0xA6U: return 0x0160U;
    case 0xA8U: return 0x0161U;
    case 0xB4U: return 0x017DU;
    case 0xB8U: return 0x017EU;
    case 0xBCU: return 0x0152U;
    case 0xBDU: return 0x0153U;
    case 0xBEU: return 0x0178U;
    default: return (uint32_t)b;
    }
}

static bool ic_cp_to_latin9(uint32_t cp, uint8_t *byte_out)
{
    switch (cp) {
    case 0x20ACU: *byte_out = 0xA4U; return true;
    case 0x0160U: *byte_out = 0xA6U; return true;
    case 0x0161U: *byte_out = 0xA8U; return true;
    case 0x017DU: *byte_out = 0xB4U; return true;
    case 0x017EU: *byte_out = 0xB8U; return true;
    case 0x0152U: *byte_out = 0xBCU; return true;
    case 0x0153U: *byte_out = 0xBDU; return true;
    case 0x0178U: *byte_out = 0xBEU; return true;
    case 0xA4U:
    case 0xA6U:
    case 0xA8U:
    case 0xB4U:
    case 0xB8U:
    case 0xBCU:
    case 0xBDU:
    case 0xBEU:
        return false;
    default:
        if (cp <= 0xFFU) {
            *byte_out = (uint8_t)cp;
            return true;
        }
        return false;
    }
}

static uint16_t ic_read_u16(const uint8_t *p, bool le)
{
    if (le) {
        return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    }
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t ic_read_u32(const uint8_t *p, bool le)
{
    if (le) {
        return (uint32_t)p[0]
            | ((uint32_t)p[1] << 8)
            | ((uint32_t)p[2] << 16)
            | ((uint32_t)p[3] << 24);
    }
    return ((uint32_t)p[0] << 24)
        | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)
        | (uint32_t)p[3];
}

static void ic_write_u16(uint8_t *p, uint16_t v, bool le)
{
    if (le) {
        p[0] = (uint8_t)(v & 0xFFU);
        p[1] = (uint8_t)(v >> 8);
    } else {
        p[0] = (uint8_t)(v >> 8);
        p[1] = (uint8_t)(v & 0xFFU);
    }
}

static void ic_write_u32(uint8_t *p, uint32_t v, bool le)
{
    if (le) {
        p[0] = (uint8_t)(v & 0xFFU);
        p[1] = (uint8_t)((v >> 8) & 0xFFU);
        p[2] = (uint8_t)((v >> 16) & 0xFFU);
        p[3] = (uint8_t)(v >> 24);
    } else {
        p[0] = (uint8_t)(v >> 24);
        p[1] = (uint8_t)((v >> 16) & 0xFFU);
        p[2] = (uint8_t)((v >> 8) & 0xFFU);
        p[3] = (uint8_t)(v & 0xFFU);
    }
}

enum ic_dec_status {
    IC_DEC_OK = 0,
    IC_DEC_BOM_CONSUMED = 1,
    IC_DEC_INCOMPLETE = 2,
    IC_DEC_ILLEGAL = 3,
};

static enum ic_dec_status ic_decode_one(
    struct micros_iconv_state *st,
    const uint8_t *in,
    size_t inleft,
    uint32_t *cp_out,
    size_t *used_out
)
{
    switch (st->from_enc) {
    case MICROS_ICONV_ENC_ASCII:
        if (in[0] > 0x7FU) {
            return IC_DEC_ILLEGAL;
        }
        *cp_out = in[0];
        *used_out = 1U;
        return IC_DEC_OK;

    case MICROS_ICONV_ENC_ISO8859_1:
        *cp_out = in[0];
        *used_out = 1U;
        return IC_DEC_OK;

    case MICROS_ICONV_ENC_ISO8859_15:
        *cp_out = ic_latin9_to_cp(in[0]);
        *used_out = 1U;
        return IC_DEC_OK;

    case MICROS_ICONV_ENC_UTF8: {
        uint8_t b0 = in[0];

        if (b0 < 0x80U) {
            *cp_out = b0;
            *used_out = 1U;
            return IC_DEC_OK;
        }
        if (b0 >= 0xC2U && b0 <= 0xDFU) {
            if (inleft < 2U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[1] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            *cp_out = ((uint32_t)(b0 & 0x1FU) << 6) | (uint32_t)(in[1] & 0x3FU);
            *used_out = 2U;
            return IC_DEC_OK;
        }
        if (b0 >= 0xE0U && b0 <= 0xEFU) {
            if (inleft < 2U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[1] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            if ((b0 == 0xE0U && in[1] < 0xA0U) || (b0 == 0xEDU && in[1] >= 0xA0U)) {
                return IC_DEC_ILLEGAL;
            }
            if (inleft < 3U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[2] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            *cp_out = ((uint32_t)(b0 & 0x0FU) << 12)
                | ((uint32_t)(in[1] & 0x3FU) << 6)
                | (uint32_t)(in[2] & 0x3FU);
            *used_out = 3U;
            return IC_DEC_OK;
        }
        if (b0 >= 0xF0U && b0 <= 0xF4U) {
            if (inleft < 2U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[1] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            if ((b0 == 0xF0U && in[1] < 0x90U) || (b0 == 0xF4U && in[1] >= 0x90U)) {
                return IC_DEC_ILLEGAL;
            }
            if (inleft < 3U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[2] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            if (inleft < 4U) {
                return IC_DEC_INCOMPLETE;
            }
            if ((in[3] & 0xC0U) != 0x80U) {
                return IC_DEC_ILLEGAL;
            }
            *cp_out = ((uint32_t)(b0 & 0x07U) << 18)
                | ((uint32_t)(in[1] & 0x3FU) << 12)
                | ((uint32_t)(in[2] & 0x3FU) << 6)
                | (uint32_t)(in[3] & 0x3FU);
            *used_out = 4U;
            return IC_DEC_OK;
        }
        return IC_DEC_ILLEGAL;
    }

    case MICROS_ICONV_ENC_UTF16:
    case MICROS_ICONV_ENC_UTF16BE:
    case MICROS_ICONV_ENC_UTF16LE:
    case MICROS_ICONV_ENC_UCS2:
    case MICROS_ICONV_ENC_UCS2BE:
    case MICROS_ICONV_ENC_UCS2LE: {
        bool is_ucs2 = (st->from_enc == MICROS_ICONV_ENC_UCS2
            || st->from_enc == MICROS_ICONV_ENC_UCS2BE
            || st->from_enc == MICROS_ICONV_ENC_UCS2LE);
        bool has_bom = (st->from_enc == MICROS_ICONV_ENC_UTF16
            || st->from_enc == MICROS_ICONV_ENC_UCS2);
        bool le;
        uint16_t u0;

        if (inleft < 2U) {
            return IC_DEC_INCOMPLETE;
        }
        if (has_bom && st->in_bom_state == MICROS_ICONV_BOM_UNDECIDED) {
            if (in[0] == 0xFEU && in[1] == 0xFFU) {
                st->in_bom_state = MICROS_ICONV_BOM_BE;
                *used_out = 2U;
                return IC_DEC_BOM_CONSUMED;
            }
            if (in[0] == 0xFFU && in[1] == 0xFEU) {
                st->in_bom_state = MICROS_ICONV_BOM_LE;
                *used_out = 2U;
                return IC_DEC_BOM_CONSUMED;
            }
            st->in_bom_state = MICROS_ICONV_BOM_BE;
        }
        le = (st->from_enc == MICROS_ICONV_ENC_UTF16LE || st->from_enc == MICROS_ICONV_ENC_UCS2LE)
            || (has_bom && st->in_bom_state == MICROS_ICONV_BOM_LE);
        u0 = ic_read_u16(in, le);
        if (u0 >= 0xD800U && u0 <= 0xDBFFU) {
            uint16_t u1;

            if (is_ucs2) {
                return IC_DEC_ILLEGAL;
            }
            if (inleft < 4U) {
                return IC_DEC_INCOMPLETE;
            }
            u1 = ic_read_u16(in + 2, le);
            if (u1 < 0xDC00U || u1 > 0xDFFFU) {
                return IC_DEC_ILLEGAL;
            }
            *cp_out = 0x10000U + (((uint32_t)(u0 - 0xD800U) << 10) | (uint32_t)(u1 - 0xDC00U));
            *used_out = 4U;
            return IC_DEC_OK;
        }
        if (u0 >= 0xDC00U && u0 <= 0xDFFFU) {
            return IC_DEC_ILLEGAL;
        }
        *cp_out = u0;
        *used_out = 2U;
        return IC_DEC_OK;
    }

    case MICROS_ICONV_ENC_UTF32:
    case MICROS_ICONV_ENC_UTF32BE:
    case MICROS_ICONV_ENC_UTF32LE: {
        bool has_bom = (st->from_enc == MICROS_ICONV_ENC_UTF32);
        bool le;
        uint32_t cp;

        if (inleft < 4U) {
            return IC_DEC_INCOMPLETE;
        }
        if (has_bom && st->in_bom_state == MICROS_ICONV_BOM_UNDECIDED) {
            if (in[0] == 0x00U && in[1] == 0x00U && in[2] == 0xFEU && in[3] == 0xFFU) {
                st->in_bom_state = MICROS_ICONV_BOM_BE;
                *used_out = 4U;
                return IC_DEC_BOM_CONSUMED;
            }
            if (in[0] == 0xFFU && in[1] == 0xFEU && in[2] == 0x00U && in[3] == 0x00U) {
                st->in_bom_state = MICROS_ICONV_BOM_LE;
                *used_out = 4U;
                return IC_DEC_BOM_CONSUMED;
            }
            st->in_bom_state = MICROS_ICONV_BOM_BE;
        }
        le = (st->from_enc == MICROS_ICONV_ENC_UTF32LE)
            || (has_bom && st->in_bom_state == MICROS_ICONV_BOM_LE);
        cp = ic_read_u32(in, le);
        if (cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
            return IC_DEC_ILLEGAL;
        }
        *cp_out = cp;
        *used_out = 4U;
        return IC_DEC_OK;
    }

    default:
        return IC_DEC_ILLEGAL;
    }
}

static bool ic_encode_one(
    enum micros_iconv_encoding enc,
    uint32_t cp,
    uint8_t out[4],
    size_t *len_out
)
{
    switch (enc) {
    case MICROS_ICONV_ENC_ASCII:
        if (cp > 0x7FU) {
            return false;
        }
        out[0] = (uint8_t)cp;
        *len_out = 1U;
        return true;

    case MICROS_ICONV_ENC_ISO8859_1:
        if (cp > 0xFFU) {
            return false;
        }
        out[0] = (uint8_t)cp;
        *len_out = 1U;
        return true;

    case MICROS_ICONV_ENC_ISO8859_15: {
        uint8_t b = 0;

        if (!ic_cp_to_latin9(cp, &b)) {
            return false;
        }
        out[0] = b;
        *len_out = 1U;
        return true;
    }

    case MICROS_ICONV_ENC_UTF8:
        if (cp <= 0x7FU) {
            out[0] = (uint8_t)cp;
            *len_out = 1U;
        } else if (cp <= 0x7FFU) {
            out[0] = (uint8_t)(0xC0U | (cp >> 6));
            out[1] = (uint8_t)(0x80U | (cp & 0x3FU));
            *len_out = 2U;
        } else if (cp <= 0xFFFFU) {
            out[0] = (uint8_t)(0xE0U | (cp >> 12));
            out[1] = (uint8_t)(0x80U | ((cp >> 6) & 0x3FU));
            out[2] = (uint8_t)(0x80U | (cp & 0x3FU));
            *len_out = 3U;
        } else if (cp <= 0x10FFFFU) {
            out[0] = (uint8_t)(0xF0U | (cp >> 18));
            out[1] = (uint8_t)(0x80U | ((cp >> 12) & 0x3FU));
            out[2] = (uint8_t)(0x80U | ((cp >> 6) & 0x3FU));
            out[3] = (uint8_t)(0x80U | (cp & 0x3FU));
            *len_out = 4U;
        } else {
            return false;
        }
        return true;

    case MICROS_ICONV_ENC_UTF16:
    case MICROS_ICONV_ENC_UTF16BE:
    case MICROS_ICONV_ENC_UTF16LE: {
        bool le = (enc == MICROS_ICONV_ENC_UTF16LE);

        if (cp <= 0xFFFFU) {
            ic_write_u16(out, (uint16_t)cp, le);
            *len_out = 2U;
            return true;
        }
        if (cp <= 0x10FFFFU) {
            uint32_t v = cp - 0x10000U;

            ic_write_u16(out, (uint16_t)(0xD800U + (v >> 10)), le);
            ic_write_u16(out + 2, (uint16_t)(0xDC00U + (v & 0x3FFU)), le);
            *len_out = 4U;
            return true;
        }
        return false;
    }

    case MICROS_ICONV_ENC_UCS2:
    case MICROS_ICONV_ENC_UCS2BE:
    case MICROS_ICONV_ENC_UCS2LE:
        if (cp > 0xFFFFU) {
            return false;
        }
        ic_write_u16(out, (uint16_t)cp, enc == MICROS_ICONV_ENC_UCS2LE);
        *len_out = 2U;
        return true;

    case MICROS_ICONV_ENC_UTF32:
    case MICROS_ICONV_ENC_UTF32BE:
    case MICROS_ICONV_ENC_UTF32LE:
        ic_write_u32(out, cp, enc == MICROS_ICONV_ENC_UTF32LE);
        *len_out = 4U;
        return true;

    default:
        return false;
    }
}

size_t micros_iconv_core(
    struct micros_iconv_state *state,
    char **inbuf,
    size_t *inbytesleft,
    char **outbuf,
    size_t *outbytesleft,
    int *err_out
)
{
    size_t nonrev = 0;

    if (state == NULL || state->from_enc == MICROS_ICONV_ENC_NONE || state->to_enc == MICROS_ICONV_ENC_NONE) {
        if (err_out != NULL) {
            *err_out = MICROS_POSIX_EBADF;
        }
        return (size_t)-1;
    }
    if (inbuf == NULL || *inbuf == NULL) {
        state->in_bom_state = MICROS_ICONV_BOM_UNDECIDED;
        state->out_bom_emitted = false;
        return 0;
    }
    if (inbytesleft == NULL || outbuf == NULL || *outbuf == NULL || outbytesleft == NULL) {
        if (err_out != NULL) {
            *err_out = MICROS_POSIX_EINVAL;
        }
        return (size_t)-1;
    }

    while (*inbytesleft > 0) {
        uint32_t cp = 0;
        size_t used = 0;
        uint8_t encoded[8];
        size_t enc_len = 0;
        size_t bom_len = 0;
        enum ic_dec_status ds = ic_decode_one(
            state, (const uint8_t *)*inbuf, *inbytesleft, &cp, &used
        );

        if (ds == IC_DEC_BOM_CONSUMED) {
            *inbuf += used;
            *inbytesleft -= used;
            continue;
        }
        if (ds == IC_DEC_INCOMPLETE) {
            if (err_out != NULL) {
                *err_out = MICROS_POSIX_EINVAL;
            }
            return (size_t)-1;
        }
        if (ds == IC_DEC_ILLEGAL) {
            if (err_out != NULL) {
                *err_out = MICROS_POSIX_EILSEQ;
            }
            return (size_t)-1;
        }

        if (
            !state->out_bom_emitted
            && (state->to_enc == MICROS_ICONV_ENC_UTF16 || state->to_enc == MICROS_ICONV_ENC_UCS2)
        ) {
            encoded[0] = 0xFEU;
            encoded[1] = 0xFFU;
            bom_len = 2U;
        } else if (!state->out_bom_emitted && state->to_enc == MICROS_ICONV_ENC_UTF32) {
            encoded[0] = 0x00U;
            encoded[1] = 0x00U;
            encoded[2] = 0xFEU;
            encoded[3] = 0xFFU;
            bom_len = 4U;
        }

        if (!ic_encode_one(state->to_enc, cp, encoded + bom_len, &enc_len)) {
            if ((state->flags & MICROS_ICONV_FLAG_IGNORE) != 0) {
                ++nonrev;
                *inbuf += used;
                *inbytesleft -= used;
                continue;
            }
            if ((state->flags & MICROS_ICONV_FLAG_TRANSLIT) != 0) {
                if (!ic_encode_one(state->to_enc, (uint32_t)'?', encoded + bom_len, &enc_len)) {
                    if (err_out != NULL) {
                        *err_out = MICROS_POSIX_EILSEQ;
                    }
                    return (size_t)-1;
                }
                ++nonrev;
            } else {
                if (err_out != NULL) {
                    *err_out = MICROS_POSIX_EILSEQ;
                }
                return (size_t)-1;
            }
        }

        if (bom_len + enc_len > *outbytesleft) {
            if (err_out != NULL) {
                *err_out = MICROS_POSIX_E2BIG;
            }
            return (size_t)-1;
        }
        for (size_t i = 0; i < bom_len + enc_len; ++i) {
            (*outbuf)[i] = (char)encoded[i];
        }
        if (bom_len > 0) {
            state->out_bom_emitted = true;
        }
        *inbuf += used;
        *inbytesleft -= used;
        *outbuf += bom_len + enc_len;
        *outbytesleft -= bom_len + enc_len;
    }
    return nonrev;
}
