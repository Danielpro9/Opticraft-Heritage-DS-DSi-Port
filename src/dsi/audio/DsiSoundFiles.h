#pragma once

// DSi and DS sound files. The game's sounds are converted BY HAND, outside the port,
// to mono IMA-ADPCM .wav files (format 0x11, 1024-byte blocks) and kept in resources_dsi/
// -- on the SD card, or inside assets.pak (DS: the ROM's own file system). The port only
// plays them: the sound hardware reads the ADPCM data straight from main RAM, and the music
// stream decodes blocks as it goes. There is no conversion on the console.
//
// Each block header repeats the encoder state reached at the end of the previous block;
// dsiLoadSoundFile() drops every header after the first, which is the single stream the
// hardware decodes (one 4-byte header, then 4-bit samples).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// A sound to play, in the hardware's own form.
struct DsiSoundData
{
	std::vector<std::uint8_t> data; // ADPCM: header + nibbles; PCM16: samples. Word-padded.
	int rate = 0;
	bool adpcm = true;
};

// The file to play for a sound URL registered from resources_dsi/ (a .wav), else empty.
std::string dsiFindConvertedSound(const std::string &soundUrl);

// A sound file for reading: a loose file, or one entry of the mounted assets.pak
// ("pak://" path) read in place. The handle is positioned at the start of the file;
// *base is where it starts in that handle and *size its length. nullptr if it cannot be opened.
std::FILE *dsiOpenAudioFile(const std::string &path, long *base, long *size);
bool dsiAudioFileExists(const std::string &path);

// Reads a .wav (IMA-ADPCM as above, or plain 16-bit mono PCM) into hardware-playable form.
// false on anything it does not understand.
bool dsiLoadSoundFile(const std::string &path, DsiSoundData &out);

// Decodes IMA-ADPCM blocks to 16-bit PCM, continuing from `state` across calls: the music
// stream reads its file in pieces. Returns the number of samples written.
struct DsiAdpcmDecoder
{
	int predictor = 0;
	int index = 0;
	bool primed = false;
};
int dsiDecodeAdpcmBlock(DsiAdpcmDecoder &state, const std::uint8_t *block, int blockBytes, std::int16_t *out);
