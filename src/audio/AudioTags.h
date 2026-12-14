#pragma once

/**
 * @file AudioTags.h
 * @brief The text tags of an audio file (MP4 iTunes atoms, MP3 ID3v2 frames), and how an
 * audiobook reads them.
 *
 * Audiobook files follow the music fields: the book is the album, the author the artist and the
 * narrator the composer (as Audiobookshelf reads them), with the track title for a single file
 * that has no album.
 */

#include <string>

struct AudioTags {
  std::string title;        ///< ©nam, TIT2
  std::string album;        ///< ©alb, TALB
  std::string artist;       ///< ©ART, TPE1
  std::string albumArtist;  ///< aART, TPE2
  std::string composer;     ///< ©wrt, TCOM
  std::string narrator;     ///< ©nrt (some taggers write the narrator there)
  std::string year;         ///< ©day, TYER / TDRC
  std::string genre;        ///< ©gen, TCON
  std::string description;  ///< desc / ldes / ©cmt, COMM

  std::string bookTitle() const { return !album.empty() ? album : title; }
  std::string author() const { return !artist.empty() ? artist : albumArtist; }
  std::string reader() const { return !narrator.empty() ? narrator : composer; }
};
