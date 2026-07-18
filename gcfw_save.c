#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

static void die(const char *message) {
    fprintf(stderr, "error: %s\n", message);
    exit(EXIT_FAILURE);
}

static unsigned char *read_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        perror(path);
        exit(EXIT_FAILURE);
    }
    if (fseek(file, 0, SEEK_END) != 0) die("cannot seek input");
    long end = ftell(file);
    if (end < 0 || (unsigned long)end > SIZE_MAX) die("input is too large");
    rewind(file);

    *length = (size_t)end;
    unsigned char *data = malloc(*length ? *length : 1);
    if (data == NULL) die("out of memory");
    if (*length && fread(data, 1, *length, file) != *length) die("cannot read input");
    if (fclose(file) != 0) die("cannot close input");
    return data;
}

static void write_file(const char *path, const unsigned char *data, size_t length) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        perror(path);
        exit(EXIT_FAILURE);
    }
    if (length && fwrite(data, 1, length, file) != length) die("cannot write output");
    if (fclose(file) != 0) die("cannot close output");
}

static int b64_value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned char *base64_decode(const unsigned char *input, size_t input_len,
                                    size_t *output_len) {
    unsigned char *clean = malloc(input_len ? input_len : 1);
    if (clean == NULL) die("out of memory");
    size_t clean_len = 0;
    for (size_t i = 0; i < input_len; i++) {
        if (!isspace(input[i])) clean[clean_len++] = input[i];
    }
    if (clean_len == 0 || clean_len % 4 != 0) die("invalid Base64 length");

    size_t padding = (clean[clean_len - 1] == '=') + (clean[clean_len - 2] == '=');
    *output_len = clean_len / 4 * 3 - padding;
    unsigned char *output = malloc(*output_len ? *output_len : 1);
    if (output == NULL) die("out of memory");

    size_t written = 0;
    for (size_t i = 0; i < clean_len; i += 4) {
        int a = b64_value(clean[i]);
        int b = b64_value(clean[i + 1]);
        int c = clean[i + 2] == '=' ? 0 : b64_value(clean[i + 2]);
        int d = clean[i + 3] == '=' ? 0 : b64_value(clean[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 ||
            (i + 4 != clean_len && (clean[i + 2] == '=' || clean[i + 3] == '=')) ||
            (clean[i + 2] == '=' && clean[i + 3] != '=')) {
            die("invalid Base64 data");
        }
        uint32_t group = ((uint32_t)a << 18) | ((uint32_t)b << 12) |
                         ((uint32_t)c << 6) | (uint32_t)d;
        if (written < *output_len) output[written++] = group >> 16;
        if (written < *output_len) output[written++] = group >> 8;
        if (written < *output_len) output[written++] = group;
    }
    free(clean);
    return output;
}

static unsigned char *base64_encode(const unsigned char *input, size_t input_len,
                                    size_t *output_len) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (input_len > (SIZE_MAX - 2) / 3) die("input is too large");
    *output_len = ((input_len + 2) / 3) * 4;
    unsigned char *output = malloc(*output_len ? *output_len : 1);
    if (output == NULL) die("out of memory");
    size_t out = 0;
    for (size_t i = 0; i < input_len; i += 3) {
        size_t left = input_len - i;
        uint32_t group = (uint32_t)input[i] << 16;
        if (left > 1) group |= (uint32_t)input[i + 1] << 8;
        if (left > 2) group |= input[i + 2];
        output[out++] = alphabet[(group >> 18) & 63];
        output[out++] = alphabet[(group >> 12) & 63];
        output[out++] = left > 1 ? alphabet[(group >> 6) & 63] : '=';
        output[out++] = left > 2 ? alphabet[group & 63] : '=';
    }
    return output;
}

/*
 * PlayerProgressData appends 16 character checksum to the b64 text
 * not part of the b64 or zlib stream
 */
static void save_checksum(const unsigned char *text, size_t length, char output[17]) {
    static const int64_t initial[] = {72348482, 31264582};
    static const int64_t shifter[] = {27931, 90542};
    static const int64_t modulo[] = {94382618, 90542157};
    static const int64_t bloater[] = {76, 122};
    int64_t checks[2];

    for (int step = 0; step < 2; step++) {
        int64_t check = initial[step];
        for (size_t i = 0; i < length; i++) {
            check = check * ((int64_t)text[i] + bloater[step] + (int64_t)i * 111) %
                    (modulo[step] - 105) + shifter[step] - 5;
        }
        check = check % 89999999 + 10000000;
        checks[step] = check < 0 ? -check : check;
    }
    if (snprintf(output, 17, "%08lld%08lld", (long long)checks[0],
                 (long long)checks[1]) != 16) {
        die("cannot format save checksum");
    }
}

static unsigned char *inflate_data(const unsigned char *input, size_t input_len,
                                   size_t *output_len) {
    z_stream stream = {0};
    if (inflateInit(&stream) != Z_OK) die("cannot initialize zlib inflater");
    size_t capacity = input_len < 4096 ? 4096 : input_len * 2;
    unsigned char *output = malloc(capacity);
    if (output == NULL) die("out of memory");
    stream.next_in = (Bytef *)input;
    stream.avail_in = input_len > UINT_MAX ? UINT_MAX : (uInt)input_len;
    size_t consumed = stream.avail_in;

    for (;;) {
        if (stream.total_out == capacity) {
            if (capacity > SIZE_MAX / 2) die("decompressed data is too large");
            capacity *= 2;
            unsigned char *grown = realloc(output, capacity);
            if (grown == NULL) die("out of memory");
            output = grown;
        }
        stream.next_out = output + stream.total_out;
        stream.avail_out = (uInt)((capacity - stream.total_out) > UINT_MAX ? UINT_MAX : capacity - stream.total_out);
        int status = inflate(&stream, Z_NO_FLUSH);
        if (status == Z_STREAM_END) break;
        if (status != Z_OK) die("invalid or unsupported zlib stream");
        if (stream.avail_in == 0 && consumed < input_len) {
            size_t remaining = input_len - consumed;
            stream.next_in = (Bytef *)input + consumed;
            stream.avail_in = remaining > UINT_MAX ? UINT_MAX : (uInt)remaining;
            consumed += stream.avail_in;
        } else if (stream.avail_in == 0 && stream.avail_out != 0) {
            die("truncated zlib stream");
        }
    }
    *output_len = stream.total_out;
    inflateEnd(&stream);
    return output;
}

static unsigned char *deflate_data(const unsigned char *input, size_t input_len,
                                   size_t *output_len) {
    if (input_len > ULONG_MAX) die("input is too large for zlib");
    uLongf bound = compressBound((uLong)input_len);
    unsigned char *output = malloc(bound ? bound : 1);
    if (output == NULL) die("out of memory");
    int status = compress2(output, &bound, input, (uLong)input_len, Z_BEST_COMPRESSION);
    if (status != Z_OK) die("zlib compression failed");
    *output_len = bound;
    return output;
}

int main(int argc, char **argv) {
    if (argc != 4 || (strcmp(argv[1], "decode") && strcmp(argv[1], "encode"))) {
        fprintf(stderr, "usage: %s decode <save.dat> <payload.bin>\n"
                        "       %s encode <payload.bin> <save.dat>\n", argv[0], argv[0]);
        return EXIT_FAILURE;
    }
    size_t input_len, middle_len, output_len;
    unsigned char *input = read_file(argv[2], &input_len);
    unsigned char *middle, *output;
    if (!strcmp(argv[1], "decode")) {
        if (input_len < 16) die("save file is shorter than its checksum");
        char expected_checksum[17];
        save_checksum(input, input_len - 16, expected_checksum);
        if (memcmp(input + input_len - 16, expected_checksum, 16) != 0) {
            die("save checksum does not match");
        }
        middle = base64_decode(input, input_len - 16, &middle_len);
        output = inflate_data(middle, middle_len, &output_len);
    } else {
        middle = deflate_data(input, input_len, &middle_len);
        unsigned char *encoded = base64_encode(middle, middle_len, &output_len);
        char checksum[17];
        save_checksum(encoded, output_len, checksum);
        output = malloc(output_len + 16);
        if (output == NULL) die("out of memory");
        memcpy(output, encoded, output_len);
        memcpy(output + output_len, checksum, 16);
        free(encoded);
        output_len += 16;
    }
    write_file(argv[3], output, output_len);
    fprintf(stderr, "%s: %zu bytes -> %zu bytes\n", argv[1], input_len, output_len);
    free(input);
    free(middle);
    free(output);
    return EXIT_SUCCESS;
}
