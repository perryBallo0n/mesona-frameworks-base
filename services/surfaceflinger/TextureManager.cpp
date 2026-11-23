/*
 * Copyright (C) 2010 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <stdlib.h>
#include <stdint.h>
#include <sys/types.h>

#include <utils/Errors.h>
#include <utils/Log.h>

#include <ui/GraphicBuffer.h>

#include <GLES/gl.h>
#include <GLES/glext.h>

#include <hardware/hardware.h>

#include "clz.h"
#include "DisplayHardware/DisplayHardware.h"
#include "GLExtensions.h"
#include "TextureManager.h"

namespace android {

// ---------------------------------------------------------------------------

TextureManager::TextureManager()
    : mGLExtensions(GLExtensions::getInstance())
{
}

GLenum TextureManager::getTextureTarget(const Image* image) {
#if defined(GL_OES_EGL_image_external)
    switch (image->target) {
        case Texture::TEXTURE_EXTERNAL:
            return GL_TEXTURE_EXTERNAL_OES;
    }
#endif
    return GL_TEXTURE_2D;
}

status_t TextureManager::initTexture(Texture* texture)
{
    if (texture->name != -1UL)
        return INVALID_OPERATION;

    GLuint textureName = -1;
    glGenTextures(1, &textureName);
    texture->name = textureName;
    texture->width = 0;
    texture->height = 0;

    const GLenum target = GL_TEXTURE_2D;
    glBindTexture(target, textureName);
    glTexParameterx(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameterx(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameterx(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameterx(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);

    return NO_ERROR;
}

status_t TextureManager::initTexture(Image* pImage, int32_t format)
{
    if (pImage->name != -1UL)
        return INVALID_OPERATION;

    GLuint textureName = -1;
    glGenTextures(1, &textureName);
    pImage->name = textureName;
    pImage->width = 0;
    pImage->height = 0;

    GLenum target = GL_TEXTURE_2D;
#if defined(GL_OES_EGL_image_external)
    if (GLExtensions::getInstance().haveTextureExternal()) {
        if (format && isYuvFormat(format)) {
            target = GL_TEXTURE_EXTERNAL_OES;
            pImage->target = Texture::TEXTURE_EXTERNAL;
        }
    }
#endif

    glBindTexture(target, textureName);
    glTexParameterx(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameterx(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameterx(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameterx(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);

    return NO_ERROR;
}

bool TextureManager::isSupportedYuvFormat(int format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_YV12:
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
        return true;
    }
    return false;
}

bool TextureManager::isYuvFormat(int format)
{
    switch (format) {
    // supported YUV formats
    case HAL_PIXEL_FORMAT_YV12:
    // Legacy/deprecated YUV formats
    case HAL_PIXEL_FORMAT_YCbCr_422_SP:
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
    case HAL_PIXEL_FORMAT_YCbCr_422_I:
        return true;
    }

    // Any OEM format needs to be considered
    if (format>=0x100 && format<=0x1FF)
        return true;

    return false;
}

status_t TextureManager::initEglImage(Image* pImage,
        EGLDisplay dpy, const sp<GraphicBuffer>& buffer)
{
    LOGI("TextureManager::initEglImage: pImage=%p, dirty=%d, name=%u, buf=%p (%dx%d fmt=%d handle=%p)",
         pImage, pImage->dirty, pImage->name, buffer.get(),
         buffer->width, buffer->height, buffer->format, buffer->handle);
    status_t err = NO_ERROR;
    if (!pImage->dirty) return err;

    // free the previous image
    if (pImage->image != EGL_NO_IMAGE_KHR) {
        eglDestroyImageKHR(dpy, pImage->image);
        pImage->image = EGL_NO_IMAGE_KHR;
    }

    // construct an EGL_NATIVE_BUFFER_ANDROID
    android_native_buffer_t* clientBuf = buffer->getNativeBuffer();

    // create the new EGLImageKHR
    const EGLint attrs[] = {
            EGL_IMAGE_PRESERVED_KHR,    EGL_TRUE,
            EGL_NONE,                   EGL_NONE
    };
    pImage->image = eglCreateImageKHR(
            dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
            (EGLClientBuffer)clientBuf, attrs);

    if (pImage->image != EGL_NO_IMAGE_KHR) {
        if (pImage->name == -1UL) {
            initTexture(pImage, buffer->format);
        }
        const GLenum target = getTextureTarget(pImage);
        glBindTexture(target, pImage->name);
        glEGLImageTargetTexture2DOES(target, (GLeglImageOES)pImage->image);
        GLint error = glGetError();
        if (error != GL_NO_ERROR) {
            LOGE("glEGLImageTargetTexture2DOES(%p) failed err=0x%04x",
                    pImage->image, error);
            err = INVALID_OPERATION;
        } else {
            // Everything went okay!
            pImage->dirty  = false;
            pImage->width  = clientBuf->width;
            pImage->height = clientBuf->height;
        }
    } else {
        LOGE("eglCreateImageKHR() failed. err=0x%4x", eglGetError());
        err = INVALID_OPERATION;
    }
    return err;
}

static uint16_t* convertNv21ToRgb565(const GGLSurface& t)
{
    static uint8_t s_clamp[1024];
    static bool s_clamp_init = false;
    if (!s_clamp_init) {
        for (int i = 0; i < 1024; i++) {
            int v = i - 384;
            s_clamp[i] = (v < 0) ? 0 : ((v > 255) ? 255 : (uint8_t)v);
        }
        s_clamp_init = true;
    }

    static uint16_t* s_buf = NULL;
    static size_t s_buf_cap = 0;
    size_t needed = (size_t)t.width * t.height * sizeof(uint16_t);
    if (needed == 0 || !t.data) return NULL;
    if (needed > s_buf_cap) {
        uint16_t* nb = (uint16_t*)realloc(s_buf, needed);
        if (!nb) return NULL;
        s_buf = nb;
        s_buf_cap = needed;
    }

    const uint32_t w = t.width;
    const uint32_t h = t.height;
    const uint32_t stride = (t.stride > 0) ? (uint32_t)t.stride : w;
    const uint32_t vstride = (t.vstride > 0) ? (uint32_t)t.vstride : h;
    static uint8_t* s_cached_src = NULL;
    static size_t s_cached_cap = 0;
    size_t src_bytes = (size_t)stride * vstride + (size_t)stride * ((h + 1) >> 1);
    if (src_bytes > s_cached_cap) {
        uint8_t* nsrc = (uint8_t*)realloc(s_cached_src, src_bytes);
        if (nsrc) {
            s_cached_src = nsrc;
            s_cached_cap = src_bytes;
        }
    }
    const uint8_t* yPlane = (const uint8_t*)t.data;
    if (s_cached_src && s_cached_cap >= src_bytes) {
        memcpy(s_cached_src, t.data, src_bytes);
        yPlane = s_cached_src;
    }
    const uint8_t* vuPlane = yPlane + (size_t)stride * vstride;
    const uint8_t* clamp = s_clamp + 384;

    for (uint32_t y = 0; y < h; y += 2) {
        const uint8_t* yRow0 = yPlane + (size_t)y * stride;
        const uint8_t* yRow1 = (y + 1 < h) ? (yRow0 + stride) : yRow0;
        const uint8_t* vuRow = vuPlane + (size_t)(y >> 1) * stride;
        uint16_t* dst0 = s_buf + (size_t)y * w;
        uint16_t* dst1 = (y + 1 < h) ? (dst0 + w) : NULL;

        for (uint32_t x = 0; x < w; x += 2) {
            int v = (int)vuRow[x] - 128;
            int u = (int)vuRow[x + 1] - 128;
            int r_uv = 409 * v;
            int g_uv = -100 * u - 208 * v;
            int b_uv = 516 * u;

            int c00 = 298 * ((int)yRow0[x] - 16) + 128;
            dst0[x] = ((clamp[(c00 + r_uv) >> 8] & 0xF8) << 8) |
                      ((clamp[(c00 + g_uv) >> 8] & 0xFC) << 3) |
                      (clamp[(c00 + b_uv) >> 8] >> 3);

            if (x + 1 < w) {
                int c01 = 298 * ((int)yRow0[x + 1] - 16) + 128;
                dst0[x + 1] = ((clamp[(c01 + r_uv) >> 8] & 0xF8) << 8) |
                              ((clamp[(c01 + g_uv) >> 8] & 0xFC) << 3) |
                              (clamp[(c01 + b_uv) >> 8] >> 3);
            }

            if (dst1) {
                int c10 = 298 * ((int)yRow1[x] - 16) + 128;
                dst1[x] = ((clamp[(c10 + r_uv) >> 8] & 0xF8) << 8) |
                          ((clamp[(c10 + g_uv) >> 8] & 0xFC) << 3) |
                          (clamp[(c10 + b_uv) >> 8] >> 3);

                if (x + 1 < w) {
                    int c11 = 298 * ((int)yRow1[x + 1] - 16) + 128;
                    dst1[x + 1] = ((clamp[(c11 + r_uv) >> 8] & 0xF8) << 8) |
                                  ((clamp[(c11 + g_uv) >> 8] & 0xFC) << 3) |
                                  (clamp[(c11 + b_uv) >> 8] >> 3);
                }
            }
        }
    }
    return s_buf;
}

status_t TextureManager::loadTexture(Texture* texture,
        const Region& dirty, const GGLSurface& t)
{
    // LOGI loadTexture;
    if (texture->name == -1UL) {
        status_t err = initTexture(texture);
        LOGE_IF(err, "loadTexture failed in initTexture (%s)", strerror(err));
        if (err != NO_ERROR) return err;
    }

    if (texture->target != Texture::TEXTURE_2D)
        return INVALID_OPERATION;

    glBindTexture(GL_TEXTURE_2D, texture->name);

    /*
     * In OpenGL ES we can't specify a stride with glTexImage2D (however,
     * GL_UNPACK_ALIGNMENT is a limited form of stride).
     * So if the stride here isn't representable with GL_UNPACK_ALIGNMENT, we
     * need to do something reasonable (here creating a bigger texture).
     *
     * extra pixels = (((stride - width) * pixelsize) / GL_UNPACK_ALIGNMENT);
     *
     * This situation doesn't happen often, but some h/w have a limitation
     * for their framebuffer (eg: must be multiple of 8 pixels), and
     * we need to take that into account when using these buffers as
     * textures.
     *
     * This should never be a problem with POT textures
     */

    int unpack = __builtin_ctz(t.stride * bytesPerPixel(t.format));
    unpack = 1 << ((unpack > 3) ? 3 : unpack);
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);

    /*
     * round to POT if needed
     */
    if (!mGLExtensions.haveNpot()) {
        texture->NPOTAdjust = true;
        // find the smallest power-of-two that will accommodate our surface
        texture->potWidth  = 1 << (31 - clz(t.width));
        texture->potHeight = 1 << (31 - clz(t.height));
        if (texture->potWidth  < t.width)  texture->potWidth  <<= 1;
        if (texture->potHeight < t.height) texture->potHeight <<= 1;
        texture->wScale = float(t.width)  / texture->potWidth;
        texture->hScale = float(t.height) / texture->potHeight;
    } else {
        texture->NPOTAdjust = false;
        texture->potWidth  = t.width;
        texture->potHeight = t.height;
        texture->wScale = 1.0f;
        texture->hScale = 1.0f;
    }

    uint16_t* nv21Rgb565 = NULL;
    if (t.format == HAL_PIXEL_FORMAT_YCrCb_420_SP) {
        nv21Rgb565 = convertNv21ToRgb565(t);
    }

    Rect bounds(dirty.bounds());
    GLvoid* data = 0;
    if (texture->width != t.width || texture->height != t.height) {
        texture->width  = t.width;
        texture->height = t.height;

        // texture size changed, we need to create a new one
        bounds.set(Rect(t.width, t.height));
        if (nv21Rgb565) {
            if (t.width == texture->potWidth && t.height == texture->potHeight) {
                data = nv21Rgb565;
            }
        } else if (t.width  == texture->potWidth &&
            t.height == texture->potHeight &&
            t.width  == (uint32_t)t.stride) {
            // we can do it one pass only if width == stride
            data = t.data;
        }

        if (t.format == HAL_PIXEL_FORMAT_RGB_565 || nv21Rgb565) {
            if (nv21Rgb565) {
                glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
            }
            glTexImage2D(GL_TEXTURE_2D, 0,
                    GL_RGB, texture->potWidth, texture->potHeight, 0,
                    GL_RGB, GL_UNSIGNED_SHORT_5_6_5, data);
        } else if (t.format == HAL_PIXEL_FORMAT_RGBA_4444) {
            glTexImage2D(GL_TEXTURE_2D, 0,
                    GL_RGBA, texture->potWidth, texture->potHeight, 0,
                    GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, data);
        } else if (t.format == HAL_PIXEL_FORMAT_RGBA_8888 ||
                   t.format == HAL_PIXEL_FORMAT_RGBX_8888) {
            glTexImage2D(GL_TEXTURE_2D, 0,
                    GL_RGBA, texture->potWidth, texture->potHeight, 0,
                    GL_RGBA, GL_UNSIGNED_BYTE, data);
        } else if (isSupportedYuvFormat(t.format)) {
            // just show the Y plane of YUV buffers
            glTexImage2D(GL_TEXTURE_2D, 0,
                    GL_LUMINANCE, texture->potWidth, texture->potHeight, 0,
                    GL_LUMINANCE, GL_UNSIGNED_BYTE, data);
        } else {
            // oops, we don't handle this format!
            LOGE("texture=%d, using format %d, which is not "
                 "supported by the GL", texture->name, t.format);
        }
    }
    if (!data) {
        GLenum glFmt = GL_RGB;
        GLenum glType = GL_UNSIGNED_SHORT_5_6_5;
        size_t bpp = 2;

        if (nv21Rgb565) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
            glTexSubImage2D(GL_TEXTURE_2D, 0,
                    0, 0, t.width, t.height,
                    GL_RGB, GL_UNSIGNED_SHORT_5_6_5, nv21Rgb565);
        } else {
        if (t.format == HAL_PIXEL_FORMAT_RGB_565) {
            glFmt = GL_RGB;
            glType = GL_UNSIGNED_SHORT_5_6_5;
            bpp = 2;
        } else if (t.format == HAL_PIXEL_FORMAT_RGBA_4444) {
            glFmt = GL_RGBA;
            glType = GL_UNSIGNED_SHORT_4_4_4_4;
            bpp = 2;
        } else if (t.format == HAL_PIXEL_FORMAT_RGBA_8888 ||
                   t.format == HAL_PIXEL_FORMAT_RGBX_8888) {
            glFmt = GL_RGBA;
            glType = GL_UNSIGNED_BYTE;
            bpp = 4;
        } else if (isSupportedYuvFormat(t.format)) {
            glFmt = GL_LUMINANCE;
            glType = GL_UNSIGNED_BYTE;
            bpp = 1;
        }

        if ((uint32_t)t.stride == t.width) {
            glTexSubImage2D(GL_TEXTURE_2D, 0,
                    0, 0, t.width, t.height,
                    glFmt, glType, t.data);
        } else {
            size_t rowBytes = t.width * bpp;
            size_t strideBytes = t.stride * bpp;
            uint8_t* packed = (uint8_t*)malloc(rowBytes * t.height);
            if (packed) {
                const uint8_t* src = (const uint8_t*)t.data;
                for (size_t y = 0; y < t.height; y++) {
                    memcpy(packed + y * rowBytes, src + y * strideBytes, rowBytes);
                }
                glTexSubImage2D(GL_TEXTURE_2D, 0,
                        0, 0, t.width, t.height,
                        glFmt, glType, packed);
                free(packed);
            } else {
                const uint8_t* src = (const uint8_t*)t.data;
                for (size_t y = 0; y < t.height; y++) {
                    glTexSubImage2D(GL_TEXTURE_2D, 0,
                            0, y, t.width, 1,
                            glFmt, glType, src + y * strideBytes);
                }
            }
        }
        }
    }
    GLenum glErr = glGetError();
    if (glErr != GL_NO_ERROR) {
        LOGE("TextureManager::loadTexture GL error 0x%04x (fmt=%d, %ux%u)",
             glErr, t.format, t.width, t.height);
    }
    return NO_ERROR;
}

void TextureManager::activateTexture(const Texture& texture, bool filter)
{
    const GLenum target = getTextureTarget(&texture);
    if (target == GL_TEXTURE_2D) {
        glBindTexture(GL_TEXTURE_2D, texture.name);
        glEnable(GL_TEXTURE_2D);
#if defined(GL_OES_EGL_image_external)
        if (GLExtensions::getInstance().haveTextureExternal()) {
            glDisable(GL_TEXTURE_EXTERNAL_OES);
        }
    } else {
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, texture.name);
        glEnable(GL_TEXTURE_EXTERNAL_OES);
        glDisable(GL_TEXTURE_2D);
#endif
    }

    if (filter) {
        glTexParameterx(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameterx(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    } else {
        glTexParameterx(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameterx(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
}

void TextureManager::deactivateTextures()
{
    glDisable(GL_TEXTURE_2D);
#if defined(GL_OES_EGL_image_external)
    if (GLExtensions::getInstance().haveTextureExternal()) {
        glDisable(GL_TEXTURE_EXTERNAL_OES);
    }
#endif
}

// ---------------------------------------------------------------------------

}; // namespace android
