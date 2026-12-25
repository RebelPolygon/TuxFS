/* TuxFS - the few parts of GStreamer that are used, loaded at run time.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Declared here, so that GStreamer is needed neither to build nor to start
 * TuxFS. All of this has been fixed since GStreamer 1.0. */
#ifndef TUXFS_GST_H
#define TUXFS_GST_H

#include <glib-object.h>

typedef struct _GstElement GstElement;      /* a GObject */
typedef struct _GstBus GstBus;              /* a GObject */
typedef struct _GstMessage GstMessage;
typedef struct _GstSample GstSample;
typedef struct _GstCaps GstCaps;
typedef struct _GstStructure GstStructure;
typedef struct _GstTagList GstTagList;
typedef struct _GstPad GstPad;              /* a GObject */

typedef struct {
    GType    type;
    gint     refcount, lockstate;
    guint    flags;
    gpointer copy, dispose, free;
    guint    priv_uint;
    gpointer priv_pointer;
} GstMiniObject;

typedef struct {
    GstMiniObject mini_object;
    gpointer      pool;
    guint64       pts, dts, duration, offset, offset_end;
} GstBuffer;

typedef struct {
    GstMiniObject mini_object;
    int           type;
    guint64       timestamp;
    guint32       seqnum;
} GstEvent;

typedef struct {
    int      type;
    gulong   id;
    gpointer data;
    guint64  offset;
    guint    size;
} GstPadProbeInfo;

typedef struct {
    gpointer memory;
    int      flags;
    guint8  *data;
    gsize    size, maxsize;
    gpointer user_data[4], reserved[4];
} GstMapInfo;

enum { GST_STATE_NULL = 1, GST_STATE_READY, GST_STATE_PAUSED, GST_STATE_PLAYING };
enum { GST_STATE_CHANGE_FAILURE, GST_STATE_CHANGE_SUCCESS, GST_STATE_CHANGE_ASYNC,
       GST_STATE_CHANGE_NO_PREROLL };
enum { GST_FORMAT_BYTES = 2, GST_FORMAT_TIME = 3 };
enum { GST_SEEK_FLAG_FLUSH = 1, GST_SEEK_FLAG_ACCURATE = 2, GST_SEEK_FLAG_KEY_UNIT = 4 };
enum { GST_SEEK_TYPE_NONE, GST_SEEK_TYPE_SET };
enum { GST_MAP_READ = 1, GST_MAP_WRITE = 2 };
enum { GST_FLOW_OK = 0 };
enum { GST_PLAY_FLAG_VIDEO = 1, GST_PLAY_FLAG_AUDIO = 2, GST_PLAY_FLAG_TEXT = 4 };
enum { GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM = 64 };
enum { GST_PAD_PROBE_DROP, GST_PAD_PROBE_OK };
enum { GST_URI_UNKNOWN, GST_URI_SINK, GST_URI_SRC };
#define GST_SECOND G_GINT64_CONSTANT(1000000000)

/* X(return type, name, arguments) */
#define GST_FUNCTIONS(X) \
    X(gboolean, init_check, (int *, char ***, GError **)) \
    X(GstElement *, element_factory_make, (const char *, const char *)) \
    X(gpointer, element_factory_find, (const char *)) \
    X(GType, element_factory_get_type, (void)) \
    X(const char *, element_factory_get_metadata, (gpointer, const char *)) \
    X(int, element_factory_get_uri_type, (gpointer)) \
    X(gpointer, registry_get, (void)) \
    X(GList *, registry_get_feature_list, (gpointer, GType)) \
    X(void, registry_remove_feature, (gpointer, gpointer)) \
    X(char *, object_get_name, (gpointer)) \
    X(GstPad *, element_get_static_pad, (GstElement *, const char *)) \
    X(gulong, pad_add_probe, (GstPad *, int, int (*)(GstPad *, GstPadProbeInfo *, gpointer), \
                              gpointer, GDestroyNotify)) \
    X(const char *, event_type_get_name, (int)) \
    X(void, event_parse_tag, (GstEvent *, GstTagList **)) \
    X(GstMessage *, message_new_tag, (gpointer, GstTagList *)) \
    X(gboolean, element_post_message, (GstElement *, GstMessage *)) \
    X(gpointer, mini_object_ref, (gpointer)) \
    X(int, element_set_state, (GstElement *, int)) \
    X(int, element_get_state, (GstElement *, int *, int *, guint64)) \
    X(GstBus *, element_get_bus, (GstElement *)) \
    X(gboolean, element_query_position, (GstElement *, int, gint64 *)) \
    X(gboolean, element_query_duration, (GstElement *, int, gint64 *)) \
    X(gboolean, element_seek, (GstElement *, double, int, int, int, gint64, int, gint64)) \
    X(void, bus_add_signal_watch, (GstBus *)) \
    X(void, bus_remove_signal_watch, (GstBus *)) \
    X(void, message_parse_error, (GstMessage *, GError **, char **)) \
    X(void, message_parse_tag, (GstMessage *, GstTagList **)) \
    X(const GstStructure *, message_get_structure, (GstMessage *)) \
    X(const char *, structure_get_name, (const GstStructure *)) \
    X(const char *, structure_get_string, (const GstStructure *, const char *)) \
    X(gboolean, structure_get_int, (const GstStructure *, const char *, int *)) \
    X(const GValue *, structure_get_value, (const GstStructure *, const char *)) \
    X(GstCaps *, caps_from_string, (const char *)) \
    X(GstStructure *, caps_get_structure, (const GstCaps *, guint)) \
    X(GstCaps *, sample_get_caps, (GstSample *)) \
    X(GstBuffer *, sample_get_buffer, (GstSample *)) \
    X(GstBuffer *, buffer_new_allocate, (gpointer, gsize, gpointer)) \
    X(gboolean, buffer_map, (GstBuffer *, GstMapInfo *, int)) \
    X(void, buffer_unmap, (GstBuffer *, GstMapInfo *)) \
    X(void, buffer_set_size, (GstBuffer *, gssize)) \
    X(gboolean, tag_list_get_string, (const GstTagList *, const char *, char **)) \
    X(gboolean, tag_list_get_sample, (const GstTagList *, const char *, GstSample **)) \
    X(void, mini_object_unref, (gpointer)) \
    X(void, object_unref, (gpointer))

struct Gst {
#define X(ret, name, args) ret (*name) args;
    GST_FUNCTIONS(X)
#undef X
};
extern struct Gst gst;

#endif
