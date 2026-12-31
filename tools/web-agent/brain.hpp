// What decides the next act. Three of them: the `claude` command, a server that speaks OpenAI's chat completions (openai.cpp), and a person or script at the other end of standard input.
#pragma once

#include "shortcuts.hpp"

#include <string>
#include <vector>

struct Seen {
    std::string words;                 // what the window shows, for the model: all of it
    std::string earlier;               // what was read on this page and is out of view now
    std::string fresh;                 // for one that has been told the rest: what is new to it, and which it knows are still there
    std::string where;                 // which turn it is, and what there is above and below
    std::string json;                  // the same as the interface said it
    std::vector<unsigned char> image;  // a PNG of it
};

struct Choice {
    std::string json;   // the act as the interface takes it; empty: it is over
    std::string act;    // its name: also done, ask_person, hand_over, give_up
    std::string note;   // a word about why
    std::string answer, evidence;      // answer: also the question, or what the person has to do
    std::vector<std::string> choices;  // answers to choose from
    std::vector<shortcuts::Pair> shortcuts;  // with "done", when they are what it was asked for
    std::string error;  // no choice could be had
};

class Brain {
public:
    virtual ~Brain() = default;
    virtual Choice next(const std::string &task, const std::vector<std::string> &before, const Seen &seen, bool pictures) = 0;
};

// What both models are told, the form their answer has, and what comes of it.
std::string choiceSchema();
struct Place {
    bool begun = false;   // there is a window: no more `open`
    std::string first;    // the app the task began in
    std::string app;      // the name of the person's own app it works in; "": the sandboxed browser
    bool chrome = false;  // that is Chrome (or one of its family)
    bool page = false;    // ... and it is in a window the person had open, on the page they were on
    bool shortcuts = false;  // the task is the app's keyboard shortcuts, as a list
    bool sees = true;     // it may have pictures
    bool more() const { return !app.empty() && !shortcuts; }  // it may ask for other windows and apps
};
extern Place place;
std::string systemWords(bool pictures);
std::string question(const std::string &task, const std::vector<std::string> &before, const Seen &seen, bool pictures);
std::string base64(const std::vector<unsigned char> &in);
namespace stillwater::json { struct Value; }
Choice chosen(const stillwater::json::Value &v);

Brain *claudeBrain(const std::string &model);
Brain *manualBrain();
Brain *openAiBrain(const std::string &url, const std::string &model, const std::string &key);  // the base address; key: "" none

// A server's key in the keyring, by its origin (util/agent_model.hpp). An empty one takes it out.
bool keySet(const std::string &origin, const std::string &key, std::string &why);
std::string keyOf(const std::string &origin, std::string &why);
bool keyOk(const std::string &key);  // nothing in it that a header couldn't hold
