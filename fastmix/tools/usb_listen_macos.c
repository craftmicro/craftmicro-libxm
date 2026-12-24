/* Plays the audio that fastmix/examples/esp32s3_usb_stream sends over USB.
   The stream says what its sample rate is. macOS only. It uses the system's audio library, so nothing needs to be
   installed.

   Build: cc -O2 usb_listen_macos.c -framework AudioToolbox -o usb_listen
   Run:   usb_listen /dev/cu.usbmodemXXXX [seconds, default: until Ctrl-C] */

#include <AudioToolbox/AudioToolbox.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MAX_RATE 96000
#define RING (MAX_RATE * 2) /* frames: at least 2 seconds */
#define START_FRAMES (rate / 5) /* start, or restart, playing with 200 ms held */
#define MAX_FRAMES (rate / 2) /* with more than 500 ms held, skip to 200 ms */

/* Frames per second of the stream. 0 until the first packet has arrived. */
static unsigned rate;
static AudioQueueRef queue;

/* Frames received and not yet played. The reader thread writes at head, the
   audio thread reads at tail. */
static int16_t ring[RING * 2];
static atomic_uint head, tail;
static atomic_bool playing;
static atomic_uint gaps, trims;

static unsigned held(void) {
	return (atomic_load(&head) + RING - atomic_load(&tail)) % RING;
}

static void fill(void* unused, AudioQueueRef q, AudioQueueBufferRef b) {
	unsigned frames = b->mAudioDataBytesCapacity / 4;
	int16_t* out = b->mAudioData;
	if(!atomic_load(&playing) && held() >= START_FRAMES) atomic_store(&playing, true);
	if(atomic_load(&playing) && held() < frames) {
		/* The stream stopped or fell behind: play silence until
		   START_FRAMES are held again. */
		atomic_store(&playing, false);
		atomic_fetch_add(&gaps, 1);
	}
	if(held() > MAX_FRAMES) {
		/* More is held than needed, for example what the board sent
		   before this program started. Skip the oldest frames, so that
		   the delay stays short and the ring never fills. */
		atomic_store(&tail, (atomic_load(&head) + RING - START_FRAMES) % RING);
		atomic_fetch_add(&trims, 1);
	}
	if(atomic_load(&playing)) {
		unsigned t = atomic_load(&tail);
		for(unsigned i = 0; i < frames; ++i, t = (t + 1) % RING) {
			out[i * 2] = ring[t * 2];
			out[i * 2 + 1] = ring[t * 2 + 1];
		}
		atomic_store(&tail, t);
	} else {
		memset(out, 0, frames * 4);
	}
	b->mAudioDataByteSize = frames * 4;
	AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

/* Open the audio output at the stream's rate. Called for the first packet,
   and again if the rate changes (the board was given another program). */
static void open_output(unsigned new_rate) {
	if(queue) {
		AudioQueueStop(queue, true);
		AudioQueueDispose(queue, true);
		queue = NULL;
	}
	atomic_store(&playing, false);
	atomic_store(&tail, atomic_load(&head)); /* discard what is held */
	rate = new_rate;
	AudioStreamBasicDescription f = {
		.mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
		.mBytesPerPacket = 4, .mFramesPerPacket = 1, .mBytesPerFrame = 4,
		.mChannelsPerFrame = 2, .mBitsPerChannel = 16,
	};
	if(AudioQueueNewOutput(&f, fill, NULL, NULL, NULL, 0, &queue)) {
		fprintf(stderr, "cannot open the audio output at %u Hz\n", rate);
		exit(1);
	}
	for(int i = 0; i < 3; ++i) {
		AudioQueueBufferRef b;
		AudioQueueAllocateBuffer(queue, (rate / 48) * 4, &b); /* 21 ms */
		fill(NULL, queue, b);
	}
	AudioQueueStart(queue, NULL);
	printf("playing at %u Hz\n", rate);
}

int main(int argc, char** argv) {
	if(argc < 2) {
		fprintf(stderr, "usage: %s /dev/cu.usbmodemXXXX [seconds]\n", argv[0]);
		return 1;
	}
	double limit = argc > 2 ? atof(argv[2]) : 0;
	int fd = open(argv[1], O_RDWR | O_NOCTTY);
	if(fd < 0) { perror(argv[1]); return 1; }
	struct termios t;
	tcgetattr(fd, &t);
	cfmakeraw(&t);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 5; /* read() returns after 0.5 s without data */
	tcsetattr(fd, TCSANOW, &t);
	tcflush(fd, TCIFLUSH); /* discard what arrived before now */

	/* Packet: "XMP2", uint16 frames, uint16 load in 0.1%, uint32 RAM bytes,
	   uint32 sample rate, then frames * 2 int16 samples. The older packet
	   "XMPK" has no sample rate and is 48000 Hz. Bytes that are not part of
	   a packet (for example the board's start-up text) are skipped. */
	static uint8_t buf[65536];
	size_t have = 0;
	unsigned long long frames_total = 0, skipped = 0;
	unsigned peak = 0;
	time_t start = time(NULL), last = start;
	for(;;) {
		ssize_t n = read(fd, buf + have, sizeof(buf) - have);
		if(n < 0) { perror("read"); return 1; }
		have += (size_t)n;
		size_t at = 0;
		while(have - at >= 16) {
			const bool v2 = !memcmp(buf + at, "XMP2", 4);
			if(!v2 && memcmp(buf + at, "XMPK", 4)) { ++at; ++skipped; continue; }
			const size_t header = v2 ? 16 : 12;
			uint16_t frames, load;
			uint32_t ram, packet_rate = 48000;
			memcpy(&frames, buf + at + 4, 2);
			memcpy(&load, buf + at + 6, 2);
			memcpy(&ram, buf + at + 8, 4);
			if(v2) memcpy(&packet_rate, buf + at + 12, 4);
			if(frames > 4096 || packet_rate < 4000 || packet_rate > MAX_RATE) {
				++at; ++skipped; continue;
			}
			size_t size = header + (size_t)frames * 4;
			if(have - at < size) break;
			if(packet_rate != rate) open_output(packet_rate);
			const uint8_t* p = buf + at + header;
			unsigned h = atomic_load(&head);
			for(unsigned i = 0; i < frames; ++i, p += 4) {
				if((h + 1) % RING == atomic_load(&tail)) break; /* full: drop */
				memcpy(ring + h * 2, p, 4);
				unsigned a = (unsigned)abs(ring[h * 2]);
				if(a > peak) peak = a;
				h = (h + 1) % RING;
			}
			atomic_store(&head, h);
			frames_total += frames;
			at += size;
			time_t now = time(NULL);
			if(now != last) {
				last = now;
				printf("received %.1f s of audio in %ld s, generate load %.1f%%, RAM %u bytes, "
				       "peak %u, buffered %u ms, gaps %u, trims %u, skipped bytes %llu\n",
				       (double)frames_total / rate, (long)(now - start), load / 10.0, ram,
				       peak, held() * 1000 / rate, atomic_load(&gaps), atomic_load(&trims), skipped);
				fflush(stdout);
				peak = 0;
			}
		}
		memmove(buf, buf + at, have - at);
		have -= at;
		if(limit > 0 && difftime(time(NULL), start) >= limit) break;
	}
	return 0;
}
