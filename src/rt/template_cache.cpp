#include "rt/template_cache.h"

#include <utility>

// rt-lint: cold-file isolate-local template code retention
namespace nift::rt {

std::uint32_t TemplateUnit::display_offset(std::uint32_t expression) const {
    for (const auto& span : display)
        if (expression >= span.begin && expression < span.end) return span.marker;
    return expression;
}

TemplateLookup TemplateCache::lookup(std::string_view path, std::string_view source, bool website,
                                     const std::vector<std::string>& inherited_variables) {
    TemplateLookup result;
    for (auto it = units_.begin(); it != units_.end(); ++it) {
        if ((*it)->path != path || (*it)->source != source || (*it)->website != website ||
            (*it)->inherited_variables != inherited_variables) continue;
        result.unit = *it;
        result.reused = true;
        units_.splice(units_.begin(), units_, it);
        return result;
    }
    for (auto it = rejected_.begin(); it != rejected_.end(); ++it) {
        if (it->path != path || it->source != source || it->website != website ||
            it->inherited_variables != inherited_variables) continue;
        result.reason = it->reason;
        result.offset = it->offset;
        result.reused = true;
        rejected_.splice(rejected_.begin(), rejected_, it);
        return result;
    }
    auto compiled = compile_template(source, website, inherited_variables, &variable_table_);
    if (!compiled.program) {
        result.reason = std::move(compiled.reason);
        result.offset = compiled.offset;
        if (max_entries_ != 0 && source.size() <= max_bytes_) {
            rejected_.push_front({std::string(path), std::string(source), result.reason,
                                  result.offset, website, inherited_variables});
            rejected_bytes_ += rejected_.front().source.size();
            while (rejected_.size() > max_entries_ || rejected_bytes_ > max_bytes_) {
                rejected_bytes_ -= rejected_.back().source.size();
                rejected_.pop_back();
            }
        }
        return result;
    }
    auto unit = std::make_shared<TemplateUnit>();
    unit->path = std::string(path);
    unit->source = std::string(source);
    unit->source_map = SourceMap::single(unit->path, unit->source);
    unit->program = std::move(compiled.program);
    unit->website = website;
    unit->slots = std::move(compiled.slots);
    unit->display = std::move(compiled.display);
    unit->slot_scopes = std::move(compiled.slot_scopes);
    unit->inherited_variables = inherited_variables;
    unit->declares_template_variables = compiled.declares_template_variables;
    result.unit = unit;
    if (max_entries_ == 0 || unit->source.size() > max_bytes_) return result;
    // Allocate the new list node before changing retained accounting or
    // evicting valid code: bad_alloc must leave a reusable cache consistent.
#if defined(NIFT_TEMPLATE_MUTANT) && NIFT_TEMPLATE_MUTANT == 4
    bytes_ += unit->source.size();  // negative control: publish before allocation
#endif
    units_.push_front(unit);
#if !defined(NIFT_TEMPLATE_MUTANT) || NIFT_TEMPLATE_MUTANT != 4
    bytes_ += unit->source.size();
#endif
    while (units_.size() > max_entries_ || bytes_ > max_bytes_) {
        bytes_ -= units_.back()->source.size();
        units_.pop_back();
    }
    return result;
}

} // namespace nift::rt
