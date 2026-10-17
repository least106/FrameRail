#include "StrictJpeg.h"
#include <stdio.h>
#include <setjmp.h>
#include <jpeglib.h>

struct jpeg_check_error {
    struct jpeg_error_mgr manager;
    jmp_buf* jump;
    char message[JMSG_LENGTH_MAX];
};
static void fail_decode(j_common_ptr decoder)
{
    struct jpeg_check_error* error = (struct jpeg_check_error*)decoder->err;
    decoder->err->format_message(decoder, error->message);
    longjmp(*error->jump, 1);
}
static void report_message(j_common_ptr decoder, int level)
{
    if (level < 0) fail_decode(decoder);
}
int cut_validate_jpeg(const unsigned char* bytes, unsigned long count,
                      char* message, size_t capacity,
                      int (*cancelled)(void*), void* context)
{
    struct jpeg_decompress_struct decoder = {0};
    struct jpeg_check_error error = {0};
    jmp_buf jump;
    JSAMPARRAY row;
    error.jump = &jump;
    decoder.err = jpeg_std_error(&error.manager);
    error.manager.error_exit = fail_decode;
    error.manager.emit_message = report_message;
    if (setjmp(jump)) {
        snprintf(message, capacity, "%s", error.message);
        jpeg_destroy_decompress(&decoder);
        return 0;
    }
    jpeg_create_decompress(&decoder);
    decoder.mem->max_memory_to_use = 128L * 1024 * 1024;
    jpeg_mem_src(&decoder, bytes, count);
    jpeg_read_header(&decoder, TRUE);
    decoder.out_color_space = JCS_RGB;
    jpeg_start_decompress(&decoder);
    row = decoder.mem->alloc_sarray((j_common_ptr)&decoder, JPOOL_IMAGE,
                                   decoder.output_width * 3, 1);
    while (decoder.output_scanline < decoder.output_height) {
        if (cancelled && cancelled(context)) {
            snprintf(message, capacity, "cancelled");
            jpeg_abort_decompress(&decoder);
            jpeg_destroy_decompress(&decoder);
            return 0;
        }
        jpeg_read_scanlines(&decoder, row, 1);
    }
    jpeg_finish_decompress(&decoder);
    jpeg_destroy_decompress(&decoder);
    return 1;
}
