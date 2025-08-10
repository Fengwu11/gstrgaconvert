/* GStreamer
 * Copyright (C) 2021 FIXME <fixme@example.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Suite 500,
 * Boston, MA 02110-1335, USA.
 */
/**
 * SECTION:element-gstrgaconvert
 *
 * The rgaconvert element does FIXME stuff.
 *
 * <refsect2>
 * <title>Example launch line</title>
 * |[
 * gst-launch-1.0 -v fakesrc ! video/x-raw,format=NV12,width=1920,height=1080 ! rgaconvert ! video/x-raw,format=RGBA,width=640,height=480 ! fakesink
 * ]|
 * convert 1920x1080 ---> 640x480 and NV12 ---> RGBA .
 * </refsect2>
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstrgaconvert.h"
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>
#include <gst/video/video.h>
#include <rga/im2d.h>
#include "dma_alloc.h"
#include <stdio.h>

enum
{
    PROP_0,
    PROP_FLIP_DIRECTION,
};

typedef enum
{
    GST_RGA_FLIP_NONE = 0,
    GST_RGA_ROT_90 = 1 << 0,
    GST_RGA_ROT_180 = 1 << 1,
    GST_RGA_ROT_270 = 1 << 2,
    GST_RGA_FLIP_H = 1 << 3,
    GST_RGA_FLIP_V = 1 << 4,
    GST_RGA_FLIP_H_V = 1 << 5,
} GstRgaFlipDirection;
#define GST_TYPE_RGA_FLIP_DIRECTION (gst_rga_flip_direction_get_type())
static GType
gst_rga_flip_direction_get_type(void)
{
    static GType type = 0;
    static const GEnumValue values[] = {
        {GST_RGA_FLIP_NONE, "No flip", "none"},
        {GST_RGA_ROT_90, "Rotation 90", "90"},
        {GST_RGA_ROT_180, "Rotation 180", "180"},
        {GST_RGA_ROT_180, "Rotation 270", "270"},
        {GST_RGA_FLIP_H, "Horizontal flip", "horizontal"},
        {GST_RGA_FLIP_V, "Vertical flip", "vertical"},
        {GST_RGA_FLIP_H_V, "Horizontal+Vertical flip", "both"},
        {0, NULL, NULL}};
    if (!type)
    {
        type = g_enum_register_static("GstRgaFlipDirection", values);
    }
    return type;
}

struct improcess_info
{
    rga_buffer_t rga_buf;
    rga_buffer_handle_t rga_handle;
    im_handle_param_t param;
    im_rect rect;
};

GST_DEBUG_CATEGORY_STATIC(gst_rga_convert_debug_category);
#define GST_CAT_DEFAULT gst_rga_convert_debug_category

#define GST_CASE_RETURN(a, b) \
    case a:                   \
        return b

/* prototypes */

static void gst_rga_convert_set_property(GObject *object, guint prop_id,
                                         const GValue *value, GParamSpec *pspec);
static void gst_rga_convert_get_property(GObject *object, guint prop_id,
                                         GValue *value, GParamSpec *pspec);

static gboolean gst_rga_convert_start(GstBaseTransform *trans);
static gboolean gst_rga_convert_stop(GstBaseTransform *trans);

static GstCaps *gst_rga_convert_transform_caps(
    GstBaseTransform *trans, GstPadDirection direction, GstCaps *caps,
    GstCaps *filter);

static gboolean gst_rga_convert_set_info(GstVideoFilter *filter,
                                         GstCaps *incaps, GstVideoInfo *in_info, GstCaps *outcaps, GstVideoInfo *out_info);

static GstFlowReturn gst_rga_convert_transform_frame(GstVideoFilter *filter,
                                                     GstVideoFrame *inframe, GstVideoFrame *outframe);

/* pad templates */

#define VIDEO_SRC_CAPS                                                                             \
    "video/x-raw, "                                                                                \
    "format = (string) "                                                                           \
    "{ I420, YV12, NV12, NV21, Y42B, NV16, NV61, RGB16, RGB15, BGR, RGB, BGRA, RGBA, BGRx, RGBx }" \
    ", "                                                                                           \
    "width = (int) [ 1, 4096 ] ,"                                                                  \
    "height = (int) [ 1, 4096 ] ,"                                                                 \
    "framerate = (fraction) [ 0, max ]"

#define VIDEO_SINK_CAPS                                                                            \
    "video/x-raw, "                                                                                \
    "format = (string) "                                                                           \
    "{ I420, YV12, NV12, NV21, Y42B, NV16, NV61, RGB16, RGB15, BGR, RGB, BGRA, RGBA, BGRx, RGBx }" \
    ", "                                                                                           \
    "width = (int) [ 1, 8192 ] ,"                                                                  \
    "height = (int) [ 1, 8192 ] ,"                                                                 \
    "framerate = (fraction) [ 0, max ]"

/* class initialization */

G_DEFINE_TYPE_WITH_CODE(GstRgaConvert, gst_rga_convert, GST_TYPE_VIDEO_FILTER,
                        GST_DEBUG_CATEGORY_INIT(gst_rga_convert_debug_category, "rgaconvert", 0,
                                                "debug category for rgaconvert element"));

static void
gst_rga_convert_class_init(GstRgaConvertClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstBaseTransformClass *base_transform_class = GST_BASE_TRANSFORM_CLASS(klass);
    GstVideoFilterClass *video_filter_class = GST_VIDEO_FILTER_CLASS(klass);

    gobject_class->set_property = gst_rga_convert_set_property;
    gobject_class->get_property = gst_rga_convert_get_property;
    g_object_class_install_property(gobject_class,
                                    PROP_FLIP_DIRECTION,
                                    g_param_spec_enum("flip-direction",                                             // 属性名
                                                      "Flip Direction",                                             // 短描述
                                                      "Direction of image flip (none, horizontal, vertical, both)", // 详细描述
                                                      GST_TYPE_RGA_FLIP_DIRECTION,
                                                      GST_RGA_FLIP_NONE, // 默认值
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    /* Setting up pads and setting metadata should be moved to
     base_class_init if you intend to subclass this class. */
    gst_element_class_add_pad_template(GST_ELEMENT_CLASS(klass),
                                       gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                                                            gst_caps_from_string(VIDEO_SRC_CAPS)));
    gst_element_class_add_pad_template(GST_ELEMENT_CLASS(klass),
                                       gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                                                            gst_caps_from_string(VIDEO_SINK_CAPS)));

    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass),
                                          "Rockchip rga hardware convert", "Generic", "change video streams size and color via Rockchip rga",
                                          "http://github.com/higithubhi/gstreamer-rgaconvert");

    base_transform_class->passthrough_on_same_caps = TRUE;

    base_transform_class->transform_caps = GST_DEBUG_FUNCPTR(gst_rga_convert_transform_caps);

    base_transform_class->start = GST_DEBUG_FUNCPTR(gst_rga_convert_start);
    base_transform_class->stop = GST_DEBUG_FUNCPTR(gst_rga_convert_stop);
    video_filter_class->set_info = GST_DEBUG_FUNCPTR(gst_rga_convert_set_info);
    video_filter_class->transform_frame = GST_DEBUG_FUNCPTR(gst_rga_convert_transform_frame);
}

static RgaSURF_FORMAT gst_gst_format_to_rga_format(GstVideoFormat format)
{
    switch (format)
    {
        GST_CASE_RETURN(GST_VIDEO_FORMAT_I420, RK_FORMAT_YCbCr_420_P);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_YV12, RK_FORMAT_YCrCb_420_P);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_NV12, RK_FORMAT_YCbCr_420_SP);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_NV21, RK_FORMAT_YCrCb_420_SP);
#ifdef HAVE_NV12_10LE40
        GST_CASE_RETURN(
            GST_VIDEO_FORMAT_NV12_10LE40, RK_FORMAT_YCbCr_420_SP_10B);
#endif
        GST_CASE_RETURN(GST_VIDEO_FORMAT_Y42B, RK_FORMAT_YCbCr_422_P);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_NV16, RK_FORMAT_YCbCr_422_SP);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_NV61, RK_FORMAT_YCrCb_422_SP);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_RGB16, RK_FORMAT_RGB_565);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_RGB15, RK_FORMAT_RGBA_5551);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_BGR, RK_FORMAT_BGR_888);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_RGB, RK_FORMAT_RGB_888);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_BGRA, RK_FORMAT_BGRA_8888);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_RGBA, RK_FORMAT_RGBA_8888);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_BGRx, RK_FORMAT_BGRX_8888);
        GST_CASE_RETURN(GST_VIDEO_FORMAT_RGBx, RK_FORMAT_RGBX_8888);
    default:
        return RK_FORMAT_UNKNOWN;
    }
}

static gboolean gst_set_rga_info(
    struct improcess_info *info, RgaSURF_FORMAT format, guint width, guint height,
    guint hstride, guint vstride)
{
    gint pixel_stride;

    switch (format)
    {
    case RK_FORMAT_RGBX_8888:
    case RK_FORMAT_BGRX_8888:
    case RK_FORMAT_RGBA_8888:
    case RK_FORMAT_BGRA_8888:
        pixel_stride = 4;
        break;
    case RK_FORMAT_RGB_888:
    case RK_FORMAT_BGR_888:
        pixel_stride = 3;
        break;
    case RK_FORMAT_RGBA_5551:
    case RK_FORMAT_RGB_565:
        pixel_stride = 2;
        break;
    case RK_FORMAT_YCbCr_420_SP_10B:
    case RK_FORMAT_YCbCr_422_SP:
    case RK_FORMAT_YCrCb_422_SP:
    case RK_FORMAT_YCbCr_422_P:
    case RK_FORMAT_YCrCb_422_P:
    case RK_FORMAT_YCbCr_420_SP:
    case RK_FORMAT_YCrCb_420_SP:
    case RK_FORMAT_YCbCr_420_P:
    case RK_FORMAT_YCrCb_420_P:
        pixel_stride = 1;

        /* RGA requires yuv image rect align to 2 */
        width &= ~1;
        height &= ~1;
        break;
    default:
        return FALSE;
    }

    if (hstride / pixel_stride >= width)
        hstride /= pixel_stride;

    // rga_set_rect(&info->rect, 0, 0, width, height, hstride, vstride, format);
    // TODO ?
    info->param.width = width;
    info->param.height = height;
    info->param.format = format;

    info->rect.x = 0;
    info->rect.y = 0;
    info->rect.width = width;
    info->rect.height = height;

    return TRUE;
}

static gboolean
gst_rga_info_from_video_frame(struct improcess_info *info, GstVideoFrame *frame, GstMapInfo *mapInfo, GstMapFlags mapFlag)
{
    int fd = 0;
    RgaSURF_FORMAT rga_format =
        gst_gst_format_to_rga_format(GST_VIDEO_FRAME_FORMAT(frame));

    guint width = GST_VIDEO_FRAME_WIDTH(frame);
    guint height = GST_VIDEO_FRAME_HEIGHT(frame);
    guint hstride = GST_VIDEO_FRAME_PLANE_STRIDE(frame, 0);
    guint vstride = GST_VIDEO_FRAME_N_PLANES(frame) == 1
                        ? GST_VIDEO_INFO_HEIGHT(&frame->info)
                        : GST_VIDEO_INFO_PLANE_OFFSET(&frame->info, 1) / hstride;

    if (!gst_set_rga_info(info, rga_format, width, height, hstride, vstride))
    {
        return FALSE;
    }
    GstBuffer *inbuf = frame->buffer;
    if (gst_buffer_n_memory(inbuf) == 1)
    {
        GstMemory *mem = gst_buffer_peek_memory(inbuf, 0);
        gsize offset;

        if (gst_is_dmabuf_memory(mem))
        {
            gst_memory_get_sizes(mem, &offset, NULL);
            if (!offset)
                fd = gst_dmabuf_memory_get_fd(mem);
        }
    }

    if (fd <= 0)
    {
        gst_buffer_map(inbuf, mapInfo, mapFlag);
        void *src = mapInfo->data;
        info->rga_handle = importbuffer_virtualaddr(src, &info->param);
    }
    else
    {
        info->rga_handle = importbuffer_fd(fd, &info->param);
    }

    if (info->rga_handle <= 0)
    {
        // printf("src handle error %d\n", rga_handle_src);
        return FALSE;
    }
    info->rga_buf = wrapbuffer_handle(info->rga_handle, info->param.width, info->param.height,
                                      info->param.format, info->param.width, info->param.height);

    return TRUE;
}

static GstCaps *gst_rga_convert_transform_caps(
    GstBaseTransform *trans, GstPadDirection direction, GstCaps *caps,
    GstCaps *filter)
{
    GST_DEBUG_OBJECT(trans,
                     "transform direction %s : caps=%" GST_PTR_FORMAT "    filter=%" GST_PTR_FORMAT,
                     direction == GST_PAD_SINK ? "sink" : "src",
                     caps,
                     filter);

    GstCaps *ret;
    GstStructure *structure;
    GstCapsFeatures *features;
    gint i, n;

    ret = gst_caps_new_empty();
    n = gst_caps_get_size(caps);
    for (i = 0; i < n; i++)
    {
        structure = gst_caps_get_structure(caps, i);
        features = gst_caps_get_features(caps, i);

        /* If this is already expressed by the existing caps
         * skip this structure */
        if (i > 0 && gst_caps_is_subset_structure_full(ret, structure, features))
            continue;

        /* make copy */
        structure = gst_structure_copy(structure);

        if (direction == GST_PAD_SRC)
        {
            // rga输出最大4096
            gst_structure_set(structure,
                              "width",
                              GST_TYPE_INT_RANGE,
                              1,
                              4096,
                              "height",
                              GST_TYPE_INT_RANGE,
                              1,
                              4096,
                              NULL);
        }
        else
        {
            // 输入最大8192
            gst_structure_set(structure,
                              "width",
                              GST_TYPE_INT_RANGE,
                              1,
                              8192,
                              "height",
                              GST_TYPE_INT_RANGE,
                              1,
                              8192,
                              NULL);
        }
        if (!gst_caps_features_is_any(features))
        {
            gst_structure_remove_fields(structure, "format", "colorimetry", "chroma-site", NULL);
        }

        gst_caps_append_structure_full(ret, structure, gst_caps_features_copy(features));
    }

    if (filter)
    {
        GstCaps *intersection;

        intersection =
            gst_caps_intersect_full(filter, ret, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(ret);
        ret = intersection;
    }

    GST_DEBUG_OBJECT(trans, "returning caps: %" GST_PTR_FORMAT, ret);

    return ret;
}

static void
gst_rga_convert_init(GstRgaConvert *rgaconvert)
{
}

static gboolean
gst_rga_convert_start(GstBaseTransform *trans)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(trans);

    GST_DEBUG_OBJECT(rgaconvert, "start");

    // 提前申请足够的DMA内存用于flip
    rgaconvert->flip_buf_size = 4096 * 4096 * 4; // 按最大的一帧算，避免不够。
    int ret = dma_buf_alloc(DMA_HEAP_DMA32_UNCACHED_PATH, rgaconvert->flip_buf_size, &rgaconvert->flip_buf_fd, (void **)&rgaconvert->flip_vir_addr);
    if (ret)
    {
        printf("dma buf alloc fail :%d \n", ret);
        return FALSE;
    }
    printf("dma buf alloc fd :%d \n", rgaconvert->flip_buf_fd);

    //  old api?
    //  c_RkRgaInit();
    return TRUE;
}

static gboolean
gst_rga_convert_stop(GstBaseTransform *trans)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(trans);

    GST_DEBUG_OBJECT(rgaconvert, "stop");

    // 释放DMA flip内存
    if (rgaconvert->flip_vir_addr && rgaconvert->flip_buf_fd > 0)
    {
        printf("dma buf free fd :%d \n", rgaconvert->flip_buf_fd);
        dma_buf_free(rgaconvert->flip_buf_size, &rgaconvert->flip_buf_fd, rgaconvert->flip_vir_addr);
        rgaconvert->flip_buf_fd = -1;
        rgaconvert->flip_vir_addr = NULL;
    }

    //   old api?
    //  c_RkRgaDeInit();
    return TRUE;
}

static gboolean
gst_rga_convert_set_info(GstVideoFilter *filter, GstCaps *incaps,
                         GstVideoInfo *in_info, GstCaps *outcaps, GstVideoInfo *out_info)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(filter);
    GST_DEBUG_OBJECT(rgaconvert, "set_info");

    GstVideoFormat in_format = GST_VIDEO_INFO_FORMAT(in_info);
    GstVideoFormat out_format = GST_VIDEO_INFO_FORMAT(out_info);

    if (gst_gst_format_to_rga_format(in_format) == RK_FORMAT_UNKNOWN || gst_gst_format_to_rga_format(out_format) == RK_FORMAT_UNKNOWN)
    {
        GST_INFO_OBJECT(filter, "don't support format. in format=%d,out format=%d", in_format, out_format);
        return FALSE;
    }
    return TRUE;
}

/* transform */
static GstFlowReturn
gst_rga_convert_transform_frame(GstVideoFilter *filter, GstVideoFrame *inframe,
                                GstVideoFrame *outframe)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(filter);

    GST_DEBUG_OBJECT(rgaconvert, "transform_frame");

    GstMapInfo inMapinfo = {
        0,
    };
    GstMapInfo outMapinfo = {
        0,
    };

    rga_buffer_t pat = {0};
    im_rect prect = {0};
    int usage = 0;

    struct improcess_info src_info = {
        0,
    };
    struct improcess_info dst_info = {
        0,
    };

    if (!gst_rga_info_from_video_frame(
            &src_info, inframe, &inMapinfo, GST_MAP_READ))
    {
        return GST_FLOW_ERROR;
    }
    if (!gst_rga_info_from_video_frame(
            &dst_info, outframe, &outMapinfo, GST_MAP_WRITE))
    {
        return GST_FLOW_ERROR;
    }

    // TODO
    if (rgaconvert->flip_direction != GST_RGA_FLIP_NONE)
    {
        // printf("flip:%d fd:%d \n", rgaconvert->flip_direction, rgaconvert->flip_buf_fd);
        //  video_flip 处理视频翻转
        rga_buffer_handle_t flip_handle = importbuffer_fd(rgaconvert->flip_buf_fd, &src_info.param);
        rga_buffer_t flip_buf = wrapbuffer_handle(flip_handle, src_info.param.width, src_info.param.height,
                                                  src_info.param.format, src_info.param.width, src_info.param.height);
        int ret = imflip(src_info.rga_buf, flip_buf, rgaconvert->flip_direction); // 枚举值与librga库内枚举值对应
        if (ret != IM_STATUS_SUCCESS)
        {
            printf("imflip failed, %s\n", imStrError((IM_STATUS)ret));
            return GST_FLOW_ERROR;
        }

        // if (IM_STATUS_NOERROR != imcheck(flip_buf, dst_info.rga_buf, src_info.rect, dst_info.rect))
        // {
        //     printf("imcheck error! \n");
        // }

        IM_STATUS ret_rga = IM_STATUS_NOERROR;
        ret_rga = improcess(flip_buf, dst_info.rga_buf, pat, src_info.rect, dst_info.rect, prect, usage);
        if (ret_rga <= 0)
        {
            printf("Error on improcess STATUS=%d\n", ret_rga);
            printf("RGA error message: %s\n", imStrError((IM_STATUS)ret_rga));
            return GST_FLOW_ERROR;
        }

        if (flip_handle > 0)
        {
            releasebuffer_handle(flip_handle);
        }
    }
    else
    {
        // gboolean ret = TRUE;
        IM_STATUS ret_rga = IM_STATUS_NOERROR;
        ret_rga = improcess(src_info.rga_buf, dst_info.rga_buf, pat, src_info.rect, dst_info.rect, prect, usage);
        if (ret_rga <= 0)
        {
            printf("Error on improcess STATUS=%d\n", ret_rga);
            printf("RGA error message: %s\n", imStrError((IM_STATUS)ret_rga));
            return GST_FLOW_ERROR;
        }
    }
    if (src_info.rga_handle > 0)
    {
        releasebuffer_handle(src_info.rga_handle);
        src_info.rga_handle = 0;
    }
    if (dst_info.rga_handle > 0)
    {
        releasebuffer_handle(dst_info.rga_handle);
        dst_info.rga_handle = 0;
    }

    gst_buffer_unmap(inframe->buffer, &inMapinfo);
    gst_buffer_unmap(outframe->buffer, &outMapinfo);

    // if (!ret)
    // {
    //     return GST_FLOW_ERROR;
    // }

    return GST_FLOW_OK;
}

static void
gst_rga_convert_set_property(GObject *object, guint prop_id,
                             const GValue *value, GParamSpec *pspec)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(object);

    switch (prop_id)
    {
    case PROP_FLIP_DIRECTION:
        // TODO  lock ???
        // GST_OBJECT_LOCK(rgaconvert);
        rgaconvert->flip_direction = g_value_get_enum(value);
        // GST_OBJECT_UNLOCK(rgaconvert);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
        break;
    }
}

static void
gst_rga_convert_get_property(GObject *object, guint prop_id,
                             GValue *value, GParamSpec *pspec)
{
    GstRgaConvert *rgaconvert = GST_RGA_CONVERT(object);

    switch (prop_id)
    {
    case PROP_FLIP_DIRECTION:
        // TODO  lock ???
        // GST_OBJECT_LOCK(rgaconvert);
        g_value_set_enum(value, rgaconvert->flip_direction);
        // GST_OBJECT_UNLOCK(rgaconvert);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
        break;
    }
}

static gboolean
plugin_init(GstPlugin *plugin)
{
    /* FIXME Remember to set the rank if it's an element that is meant
     to be autoplugged by decodebin. */
    return gst_element_register(plugin, "rgaconvert", GST_RANK_NONE,
                                GST_TYPE_RGA_CONVERT);
}

#ifndef VERSION
#define VERSION "1.0.0"
#endif
#ifndef PACKAGE
#define PACKAGE "rga_convert"
#endif
#ifndef PACKAGE_NAME
#define PACKAGE_NAME "rga_convert"
#endif
#ifndef GST_PACKAGE_ORIGIN
#define GST_PACKAGE_ORIGIN "https://github.com/higithubhi/gstreamer-rgaconvert.git"
#endif

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR,
                  GST_VERSION_MINOR,
                  rgaconvert,
                  "video size colorspace convert for rockchip rga hardware",
                  plugin_init, VERSION, "GPL", PACKAGE_NAME, GST_PACKAGE_ORIGIN)