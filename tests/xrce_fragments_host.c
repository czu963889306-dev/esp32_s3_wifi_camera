// Real XRCE writer and generated CompressedImage codecs. Only the peer is fake.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <uxr/client/client.h>
#include <rmw_microxrcedds_c/config.h>
#include "core/session/stream/output_reliable_stream_internal.h"
#include "core/session/submessage_internal.h"
#include "sensor_msgs/msg/detail/compressed_image__rosidl_typesupport_microxrcedds_c.h"
#include "sensor_msgs/msg/detail/compressed_image__struct.h"
#include "rosidl_typesupport_microxrcedds_c/message_type_support.h"

enum { MTU = UXR_CONFIG_UDP_TRANSPORT_MTU, MAX_JPEG = 65536 };
static uint8_t joined[MAX_JPEG + 128];
static size_t used;
static unsigned packets, batches;
static uint16_t sequence;
static bool last;

static uint16_t payload_length(const uint8_t *header)
{
    return (header[1] & FLAG_ENDIANNESS) ? header[2] | (header[3] << 8)
                                         : header[3] | (header[2] << 8);
}

static bool receive_fragment(void *arg, const uint8_t *data, size_t len)
{
    (void)arg;
    assert(!last && len > 8 && len <= MTU);
    assert(data[0] == 0x81 && data[1] == 0x80);
    assert((data[2] | (data[3] << 8)) == sequence++);
    assert(data[4] == SUBMESSAGE_ID_FRAGMENT && payload_length(data + 4) == len - 8);
    last = (data[5] & FLAG_LAST_FRAGMENT) != 0;
    assert(used + len - 8 <= sizeof(joined));
    memcpy(joined + used, data + 8, len - 8);
    used += len - 8;
    ++packets;
    return true;
}

static bool acknowledge(uxrSession *session, void *arg)
{
    (void)arg;
    unsigned before = packets;
    uxr_flash_output_streams(session);
    uxrOutputReliableStream *out = &session->streams.output_reliable[0];
    assert(packets > before && packets - before <= out->base.history);
    uxr_process_acknack(out, 0, out->last_sent + 1);
    ++batches;
    return true;
}

static void trial(unsigned history)
{
    static uint8_t slots[MTU * 32], jpeg[MAX_JPEG], decoded[MAX_JPEG];
    uxrSession session = {0};
    uxrCommunication comm = {.send_msg = receive_fragment, .mtu = MTU};
    uxr_init_session(&session, &comm, 42);
    uxrStreamId id = uxr_create_output_reliable_stream(&session, slots, MTU * history, history);
    uxrObjectId writer = uxr_object_id(1, UXR_DATAWRITER_ID);
    const message_type_support_callbacks_t *codec = ROSIDL_TYPESUPPORT_INTERFACE__MESSAGE_SYMBOL_NAME(
        rosidl_typesupport_microxrcedds_c, sensor_msgs, msg, CompressedImage)()->data;
    sensor_msgs__msg__CompressedImage image = {0};
    image.header.frame_id.data = "camera_optical_frame";
    image.header.frame_id.size = strlen(image.header.frame_id.data);
    image.format.data = "jpeg";
    image.format.size = 4;
    image.data.data = jpeg;
    image.data.capacity = sizeof(jpeg);

    // Reuse the stream across frames to exercise history ring wraparound.
    sequence = 0;
    const unsigned sizes[] = {22145, 22146, 22147, 22148, 22149, 24645,
                              44353, 44354, 44355, 44356, 44357, 61440, 65536};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        unsigned n = sizes[i];
        used = packets = batches = 0;
        last = false;
        image.data.size = n;
        for (unsigned j = 0; j < n; ++j) jpeg[j] = (uint8_t)(j * 31 + j / 251 + i);
        unsigned len = codec->get_serialized_size(&image);
        assert(len == n + 52);
        ucdrBuffer mb;
        bool fits = uxr_prepare_output_stream(&session, id, writer, &mb, len);
        if (!fits) {
            assert(uxr_prepare_output_stream_fragmented(&session, id, writer, &mb, len,
                                                        acknowledge, NULL));
        }
        assert(codec->cdr_serialize(&image, &mb));
        acknowledge(&session, NULL);
        // The regular writer aligns WRITE_DATA to 4 bytes. The streaming
        // writer omits tail padding and encodes lengths over 65535 as zero.
        assert(last && joined[0] == SUBMESSAGE_ID_WRITE_DATA);
        assert(used == len + 8 + (fits ? uxr_submessage_padding(len) : 0));
        assert(payload_length(joined) == (len + 4 > UINT16_MAX ? 0 : len + 4));
        char frame_id[64] = {0}, format[8] = {0};
        sensor_msgs__msg__CompressedImage copy = {0};
        copy.header.frame_id.data = frame_id;
        copy.header.frame_id.capacity = sizeof(frame_id);
        copy.format.data = format;
        copy.format.capacity = sizeof(format);
        copy.data.data = decoded;
        copy.data.capacity = sizeof(decoded);
        ucdr_init_buffer(&mb, joined + 8, len);
        assert(codec->cdr_deserialize(&mb, &copy) && !ucdr_buffer_remaining(&mb));
        assert(!strcmp(frame_id, image.header.frame_id.data) && !strcmp(format, "jpeg"));
        assert(copy.data.size == n && !memcmp(decoded, jpeg, n));
        printf("%u %u %u %u\n", history, n, packets, batches);
    }
}

int main(void)
{
    trial(16);
    // Use the installed RMW config to catch stale colcon artifacts.
    assert(RMW_UXRCE_STREAM_HISTORY_INPUT == 4);
    assert(RMW_UXRCE_STREAM_HISTORY_OUTPUT == 32);
    trial(RMW_UXRCE_STREAM_HISTORY_OUTPUT);
}
