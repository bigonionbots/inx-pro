/**
 * @file IfTitles.h
 * @brief Story titles for the Stories list: a Z-machine file does not carry its title.
 *
 * Kept in /games/if/.titles.tsv (file, title, author per line). A title comes from the IFDB
 * download that brought the file, from a Blorb's own metadata, or from IFDB by the story's IFID
 * (the Treaty of Babel identifier, from the file's header or an Inform UUID inside it).
 */
#pragma once

#if INX_HAS_IF

#include <map>
#include <string>
#include <vector>

namespace IfTitles {

struct Entry {
  std::string title;  ///< "" once looked up and not found (it is not asked again)
  std::string author;
};

/** By file name (in /games/if). Takes the SD lock. */
std::map<std::string, Entry> load();
/** Records `file`'s title (and saves). Takes the SD lock. */
void record(const std::string& file, const std::string& title, const std::string& author);

/**
 * What the file itself says: true with `out` filled when it names its title (a Blorb's metadata);
 * else `ifids` gets the identifiers to ask IFDB for, best first. Takes the SD lock.
 */
bool identify(const std::string& path, Entry& out, std::vector<std::string>& ifids);

}  // namespace IfTitles

#endif  // INX_HAS_IF
