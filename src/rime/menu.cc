//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-29 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <iterator>
#include <boost/scope_exit.hpp>
#include <rime/filter.h>
#include <rime/gear/translator_commons.h>
#include <rime/menu.h>
#include <rime/translation.h>

namespace rime {

namespace {
thread_local unsigned preparing_menu_count = 0;

class RetiredMenuTranslation : public FifoTranslation {
 public:
  explicit RetiredMenuTranslation(vector<an<void>> components)
      : components_(std::move(components)) {}

 private:
  vector<an<void>> components_;
};
}  // namespace

Menu::Menu() {
  merged_ = std::make_shared<MergedTranslation>(candidates_);
  result_ = merged_;
}

void Menu::AddTranslation(an<Translation> translation) {
  if (!merged_)
    return;
  *merged_ += translation;
  DLOG(INFO) << merged_->size() << " translations added.";
}

void Menu::AddFilter(Filter* filter) {
  if (merged_)
    result_ = filter->Apply(result_, &candidates_);
}

bool Menu::IsPreparing() {
  return preparing_menu_count != 0;
}

an<Translation> Menu::RetainProviders(vector<an<void>> components) {
  return New<RetiredMenuTranslation>(std::move(components));
}

void Menu::Retire(const an<Translation>& retained) {
  if (retired())
    return;
  // Prepared candidates can still refer to the old components. Drop the
  // lazy pipeline so it does not query them after the settings change.
  result_ = retained;
  merged_.reset();
}

size_t Menu::Prepare(size_t requested) {
  DLOG(INFO) << "preparing " << requested << " candidates.";
  if (candidates_.size() >= requested || result_->exhausted())
    return candidates_.size();
  ++preparing_menu_count;
  BOOST_SCOPE_EXIT_ALL(&) {
    --preparing_menu_count;
  };
  while (candidates_.size() < requested && !result_->exhausted()) {
    if (auto cand = result_->Peek()) {
      candidates_.push_back(cand);
    }
    result_->Next();
  }
  return candidates_.size();
}

Page* Menu::CreatePage(size_t page_size, size_t page_no) {
  size_t start_pos = page_size * page_no;
  size_t end_pos = start_pos + page_size;
  if (end_pos > candidates_.size()) {
    if (result_->exhausted())
      end_pos = candidates_.size();
    else
      end_pos = Prepare(end_pos);
    if (start_pos >= end_pos)
      return nullptr;
    end_pos = (std::min)(start_pos + page_size, end_pos);
  }
  Page* page = new Page;
  if (!page)
    return nullptr;
  page->page_size = page_size;
  page->page_no = page_no;
  page->is_last_page = result_->exhausted() && (end_pos == candidates_.size());
  std::copy(candidates_.begin() + start_pos, candidates_.begin() + end_pos,
            std::back_inserter(page->candidates));
  return page;
}

an<Candidate> Menu::GetCandidateAt(size_t index) {
  if (index >= candidates_.size() && index >= Prepare(index + 1)) {
    return nullptr;
  }
  return candidates_[index];
}

void Menu::YieldRepeatedAuxHead(const an<Candidate>& previous, size_t end) {
  auto word = [](const an<Candidate>& candidate, size_t length) -> an<Phrase> {
    if (!candidate || candidate->start() != 0 || candidate->end() != length)
      return nullptr;
    auto phrase = As<Phrase>(Candidate::GetGenuineCandidate(candidate));
    if (!phrase || !phrase->is_exact_match() ||
        phrase->entry().remaining_code_length ||
        (phrase->type() != "phrase" &&
         !IsUserPhraseCandidateType(phrase->type())))
      return nullptr;
    return phrase;
  };
  const auto before = word(previous, end - 1);
  if (!before || !before->AllowsAuxYield())
    return;
  const auto first = GetCandidateAt(0);
  if (!first || first->text() != previous->text())
    return;
  const auto head = word(first, end);
  if (!head || head->language() != before->language() ||
      !head->AllowsAuxYield() || !head->EndsWithCharAux())
    return;
  const auto second = GetCandidateAt(1);
  const auto next = word(second, end);
  if (next && next->language() == head->language() &&
      second->text() != first->text())
    std::swap(candidates_[0], candidates_[1]);
}

bool Menu::empty() const {
  return candidates_.empty() && result_->exhausted();
}

}  // namespace rime
