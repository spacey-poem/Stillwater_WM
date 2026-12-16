#pragma once
#include <string>
#include <vector>
namespace settings {
struct Section { std::string id, title, keywords; };
struct Page {
    std::string id, title, icon, subtitle;
    bool ported = false;
    std::vector<Section> sections;
    int order = 100;
    std::string iconSvg;
};
struct Group { std::string id, title, icon; std::vector<Page> pages; };
struct Destination { const Page *page = nullptr; std::string section; explicit operator bool() const { return page; } };
const std::vector<Group> &groups();
// A group id as plugins may write it: the old "personalize" and "desktop" are "appearance".
std::string canonicalGroup(const std::string &groupId);
void registerPluginPage(const std::string &groupId, Page page);
void clearPluginPages();
void unregisterPluginPage(const std::string &pageId);
Destination resolve(std::string target);
std::vector<const Page *> filter(const std::string &query);
std::string sectionFor(const Page &, const std::string &query);
std::string lower(std::string);
std::vector<std::string> words(const std::string &);
bool hasAll(const std::string &, const std::vector<std::string> &);
}
