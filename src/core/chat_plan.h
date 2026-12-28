#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace bd {

struct ChatSegment {
    bool isPlan = false;
    std::string text;
    nlohmann::json plan;
};

// Built-in BatchDaddy assistant + BatchPlan v1 planner prompt (same as tracker).
std::string defaultChatSystemPrompt();

// Split an assistant reply into text and ```batchplan JSON blocks.
std::vector<ChatSegment> splitBatchPlans(const std::string& text);

// Build chat messages: system prompt + trimmed history + new user message.
std::vector<std::pair<std::string, std::string>> buildChatHistory(
    const std::string& systemPrompt,
    const std::vector<std::pair<std::string, std::string>>& history,
    const std::string& userContent);

} // namespace bd
