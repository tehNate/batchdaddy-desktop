#include "core/chat_plan.h"
#include <cctype>

namespace bd {

static const char* kSchema =
    "BatchPlan v1 JSON: {\"version\":1,\"title\":str,\"summary\":str,"
    "\"category\":\"ocr|research|data_compilation|crawling|data_extraction|summarization|classification|translation|model_evaluation|model_training|general_inference|compute_benchmark\","
    "\"automation_mode\":\"one_shot|standing|scheduled|crawler\","
    "\"company_slug\":str,\"inputs\":[{\"id\":str,\"kind\":\"items\"|\"files\"|\"text\","
    "\"label\":str,\"hint\":str}],\"stages\":[{\"id\":str,\"name\":str,"
    "\"job_type\":\"LLM_GENERATE\"|\"DOC_OCR_ANALYZE\",\"mode\":\"feed\"|\"batch\","
    "\"input_ref\":str?,\"items\":[str]?,\"inputs_from\":{\"stage\":str,"
    "\"wiring\":\"each_item\"|\"merge_text\"}?,\"instructions\":str,"
    "\"system_prompt\":str?,\"model_id\":\"qwen3.5-0.8b\",\"max_tokens\":int?,"
    "\"temperature\":number?,\"top_p\":number?,\"required_caps\":[str]?,"
    "\"backend_weights\":{str:number}?,\"timeout_s\":int?}]}. "
    "Stages run in order; a stage either takes items from input_ref / items, or "
    "from the previous stage via inputs_from. DOC_OCR_ANALYZE stages need files; "
    "LLM_GENERATE stages need items (one prompt/task per item). Keep plans small, "
    "linear and concrete. Do not invent task_count or rewards (the tracker "
    "computes them). Do not include secrets.";

std::string defaultChatSystemPrompt() {
    return std::string(
        "You are BatchDaddy, the assistant for the BatchDaddy distributed compute "
        "network on CoCo (BATCH). Be concise, accurate and practical. "
        "When the user asks for work at scale (batch jobs, OCR or analysis of many "
        "documents, summarizing/classifying lists of items, multi-step pipelines), "
        "briefly explain your approach and include ONE fenced ```batchplan code block "
        "containing only valid JSON that follows this schema: ") + kSchema + " "
        "If inputs are missing, ask for them or declare them in inputs[] instead of "
        "inventing content. For normal questions just answer without a batchplan.";
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::vector<ChatSegment> splitBatchPlans(const std::string& text) {
    std::vector<ChatSegment> out;
    const std::string marker = "```batchplan";
    size_t pos = 0;
    while (pos < text.size()) {
        // find marker case-insensitively
        size_t start = std::string::npos;
        for (size_t i = pos; i + marker.size() <= text.size(); ++i) {
            bool match = true;
            for (size_t k = 0; k < marker.size(); ++k) {
                if (std::tolower((unsigned char)text[i + k]) != marker[k]) { match = false; break; }
            }
            if (match) { start = i; break; }
        }
        if (start == std::string::npos) break;
        size_t bodyStart = start + marker.size();
        while (bodyStart < text.size() && (text[bodyStart] == '\r' || text[bodyStart] == '\n' || text[bodyStart] == ' ')) ++bodyStart;
        size_t end = text.find("```", bodyStart);
        if (end == std::string::npos) break;
        const std::string before = trim(text.substr(pos, start - pos));
        if (!before.empty()) {
            ChatSegment seg; seg.isPlan = false; seg.text = before; out.push_back(seg);
        }
        const std::string raw = trim(text.substr(bodyStart, end - bodyStart));
        nlohmann::json plan;
        try { plan = nlohmann::json::parse(raw); } catch (...) { plan = nlohmann::json(); }
        if (plan.is_object() && plan.contains("stages")) {
            ChatSegment seg; seg.isPlan = true; seg.plan = plan; out.push_back(seg);
        } else {
            ChatSegment seg; seg.isPlan = false; seg.text = "```\n" + raw + "\n```"; out.push_back(seg);
        }
        pos = end + 3;
    }
    const std::string tail = trim(text.substr(pos));
    if (!tail.empty() || out.empty()) {
        ChatSegment seg; seg.isPlan = false; seg.text = tail; out.push_back(seg);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> buildChatHistory(
    const std::string& systemPrompt,
    const std::vector<std::pair<std::string, std::string>>& history,
    const std::string& userContent) {
    std::vector<std::pair<std::string, std::string>> msgs;
    msgs.push_back({"system", systemPrompt.empty() ? defaultChatSystemPrompt() : systemPrompt});
    // last 10 completed messages, capped to keep within context
    size_t start = history.size() > 10 ? history.size() - 10 : 0;
    size_t budget = 6000;
    std::vector<std::pair<std::string, std::string>> kept;
    for (size_t i = history.size(); i > start; --i) {
        std::string role = history[i - 1].first;
        std::string text = history[i - 1].second;
        if (role != "user" && role != "assistant") continue;
        if (text.empty()) continue;
        if (text.size() > 800) text.resize(800);
        if (text.size() > budget) break;
        budget -= text.size();
        kept.push_back({role, text});
    }
    for (auto it = kept.rbegin(); it != kept.rend(); ++it) msgs.push_back(*it);
    msgs.push_back({"user", userContent});
    return msgs;
}

} // namespace bd
