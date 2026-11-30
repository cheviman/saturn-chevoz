/**
 *    Name:         stb_image.c
 *    Description:  stb_image's implementation for saturn's gallery (#263): the user's pictures are PNG or JPEG.
 *                  The header is the SDK's copy (tools/third_party/stb, v2.27, public domain or MIT), not a
 *                  second one; tools/ builds its own with PNG only.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"
