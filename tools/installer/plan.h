// plan.h -- what an install will take on this PC, said before it starts: time, space, downloads. Only read, nothing asked
// of the internet.
#pragma once
#include <string>

struct Plan
{
    std::string time, space, downloads;
    bool full = false;     // not enough free space
};

// root: the port's folder. whole: the game's copy in it is there already (an install again)
Plan MakePlan(const std::string& root, bool whole, bool copies = false);   // copies: (Linux) the game's files are put into the folder too
