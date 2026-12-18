// The device's accelerometer, from sensorfw, as webOS's joystick axes; see accel.c.
#ifndef ACCEL_H
#define ACCEL_H

#include <stddef.h>

// One reading in sensorfw's frame (Android's: flat on its back z is +1000), milli-g.
struct accel_xyz {
    float x, y, z;
};

// The bytes sensord sends on a session's socket: one tag byte, then frames of a
// 32-bit count and that many 24-byte samples (64-bit time, float x, y, z, 4 pad).
struct accel_stream {
    int tagged;                         // the tag byte is read
    int broken;                         // a count no sensord sends: nothing more is read
    unsigned left;                      // samples still to come in this frame
    unsigned char part[24];             // the start of a count or sample cut off by a read
    size_t npart;
    int have;                           // a sample has arrived
    struct accel_xyz last;
};

#define ACCEL_SAMPLE_SIZE 24
#define ACCEL_MAX_COUNT   4096          // more in one frame than sensord ever buffers

void accel_stream_init(struct accel_stream *s);
// Takes n bytes of the stream; returns the number of samples completed in them.
unsigned accel_stream_feed(struct accel_stream *s, const void *data, size_t n);

// Which of the three axes are negated: "xyz" letters, case ignored; anything
// else in the text is not a letter for an axis and is ignored.
unsigned accel_flips(const char *spec);
// Joystick axis 0, 1 or 2 for a reading: as Palm's SDL, g * 32768 clamped to a
// short, axis 0 from x, axis 1 from -y, axis 2 from z, then negated if flipped.
short accel_axis(const struct accel_xyz *r, int axis, unsigned flips);

// A reading in the device's frame given in the frame of a title's picture
// turned a quarter on the card (present_geom.h): turn 1 with the picture's top
// at the card's right, 3 at its left, anything else left as it is. A title
// reads its tilt in its own screen's axes, which on the phone it was made for
// were the device's; turned on this card they are a quarter apart.
void accel_turn(struct accel_xyz *r, int turn);

// The sensor session for the title. accel_open is made once; a failure leaves
// the axes level. accel_read gives the newest reading, or 0 while none came.
int accel_open(void);
int accel_read(struct accel_xyz *out);
void accel_close(void);

#endif
