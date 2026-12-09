// Rate conversion, in one place (docs/audio-architecture.md, section 7). A Kaiser-windowed sinc,
// 64 zero crossings a side, cut off just under half the lower of the two rates: flat to 0.87 of
// that half rate, nothing above it left over 110 dB down. Not for the audio thread (it allocates).
//
// A stream: push input as it comes, pull what is ready, end it and pull the rest. Output frame n
// is the input at time n * in_rate / out_rate: nothing is delayed, an impulse stays where it is.
// The output does not depend on how the input was cut into pushes.
#ifndef SRC_H
#define SRC_H

struct src;

struct src *src_new(double in_rate, double out_rate, int channels); // NULL when it cannot be
void src_free(struct src *s);
int src_push(struct src *s, const float *in, int frames); // interleaved; 0, or -1 out of memory
void src_end(struct src *s);                              // no more input: the rest can be pulled
int src_pull(struct src *s, float *out, int max_frames);  // frames written (0: push more, or done)
long long src_frames_out(double in_rate, double out_rate, long long frames_in); // what a whole input gives

// A whole buffer at once. Returns the frames in *out (malloc'd, the caller's to free), or -1.
int src_convert(const float *in, int frames, int channels, double in_rate, double out_rate, float **out);

#endif
