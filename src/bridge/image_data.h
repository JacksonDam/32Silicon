#ifndef S32_IMAGE_DATA_H
#define S32_IMAGE_DATA_H

#include <CoreGraphics/CoreGraphics.h>
#include <stddef.h>
#include <stdint.h>

/* how much of the program's memory from data on is there, at most size */
size_t s32_readable(uint32_t data, size_t size);

/* The image shows the span bytes of the program's memory at data, of which shown is a copy that lives as long as the image. */
void s32_image_reads(CGImageRef image, CGDataProviderRef given, uint32_t data, const void *shown, size_t span);
CGImageRef s32_image_part(CGImageRef whole, CGRect part);
CGImageRef s32_image_copy(CGImageRef whole);
/* what the program gets as the provider of such an image, kept by the image */
CGDataProviderRef s32_image_given_provider(CGImageRef image);

/* The image with what the program's memory holds now, retained. Only these rows have to be right. */
CGImageRef s32_image_now(CGImageRef image, size_t first, size_t rows);
void s32_draw_image(CGContextRef context, CGRect rect, CGImageRef image);
void s32_context_has_shadow(CGContextRef context);

#endif
