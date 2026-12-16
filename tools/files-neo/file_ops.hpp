#pragma once
// One-shot file actions for the Files window: names (checks, free names), rename, new folders,
// the trash (restore, delete permanently, empty) and the undo record they leave. The original
// Files app's FileOps (files/fileops.cpp) is the reference. Copy and move jobs are transfers.hpp.
//
// Everything here returns "" on success, else a message ready to show.
#include <string>
#include <vector>

namespace files::ops {

// A name rename()/makeFolder() would accept in dir, or why not. except: the item being renamed
// (its own name is not "taken").
std::string checkName(const std::string &dir, const std::string &name, const std::string &except = {});

// A first free "name", "name (2)", ... in dir. keepExt: "photo (2).jpg" rather than "photo.jpg (2)".
std::string freeName(const std::string &dir, const std::string &name, bool keepExt = true);

// Renames path to newName (in its folder); *newPath gets where it went.
std::string rename(const std::string &path, const std::string &newName, std::string *newPath = nullptr);

// Makes dir/name (numbered when taken; "New folder" when empty); *made gets its path.
std::string makeFolder(const std::string &dir, const std::string &name, std::string *made = nullptr);

// ── The trash (freedesktop spec: <trash>/files/<name> with <trash>/info/<name>.trashinfo) ──
// The home trash ($XDG_DATA_HOME/Trash) and its files folder.
std::string homeTrash();
std::string homeTrashFiles();
// An item at the top of a trash's files folder (the home trash or a drive's .Trash-$uid).
bool isTrashItem(const std::string &path);
// Whether path is a trash's files folder itself (the Trash place).
bool isTrashFolder(const std::string &path);
// Where a trashed item came from (absolute) and when it was trashed ("2026-11-22T10:15:00").
bool trashInfo(const std::string &trashedPath, std::string *origin, std::string *deletedAt = nullptr);
// Puts a trashed item back where it was (alongside, numbered, when the name was taken since).
std::string restore(const std::string &trashedPath, std::string *restoredTo = nullptr);
// Removes a file or a whole folder for good (and its trash record, for a trashed item).
std::string deletePermanently(const std::string &path);
// Empties the home trash.
std::string emptyTrash();
// How many items the home trash holds.
int trashCount();

// "“name”" for one path, "3 items" for more: for messages.
std::string names(const std::vector<std::string> &paths);

// ── Undo ── what the last trash or rename did, to put back (the original's UndoStep)
struct UndoStep {
    // Replace: a file rewritten in place (a document's properties): moves are {the old file kept
    // aside, the file}, and an undo puts the old one back over it
    enum Kind { Trash, Rename, Tidy, Replace } kind = Trash;
    std::vector<std::pair<std::string, std::string>> moves;  // {where it is now, where it goes back}
    std::vector<std::string> made;  // folders a tidy-up made: removed again when empty
};
// "Undo trash", "Undo trash of 3 items", "Undo rename", "Undo tidy-up", "Undo the change".
std::string undoText(const UndoStep &step);
// Moves everything back (a trashed item's record goes); a name taken since is left alone.
std::string undo(const UndoStep &step);

// A tidy-up: each {file, folder name} moves its file into dir/folder (made when it isn't there;
// a name taken in it gets a free one). Files only, renames in place (one file system). *step
// gets what it did; the message names what didn't move.
std::string tidy(const std::string &dir, const std::vector<std::pair<std::string, std::string>> &moves, UndoStep *step);

}  // namespace files::ops
