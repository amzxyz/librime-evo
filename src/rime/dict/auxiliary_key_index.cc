// Copyright RIME Developers
// Distributed under the BSD License
//
#include <rime/dict/auxiliary_key_index.h>
#include <algorithm>
#include <numeric>
#include <boost/crc.hpp>
#include <rime/algo/atomic_file.h>
#include <rime/config.h>
#include <rime/config/resource_config.h>
#include <rime/resource.h>
#include <rime/service.h>

namespace rime {
namespace {

// Followed by a MARISA image, key_count + 1 offsets and original_count IDs.
struct alignas(8) Header {
  uint32_t version;
  uint32_t db_checksum;
  uint32_t layout_checksum;
  uint32_t image_size;
  uint32_t key_count;
  uint32_t original_count;
  uint32_t body_checksum;
  uint32_t reserved;
};
constexpr uint32_t kVersion = 0x41555801;  // AUX 1

uint32_t Checksum(std::string_view bytes) {
  boost::crc_32_type crc;
  crc.process_bytes(bytes.data(), bytes.size());
  return crc.checksum();
}

bool ParseMapping(const string& rule, std::array<unsigned char, 256>* table) {
  const auto n = rule.find('>');
  if (!n || n == string::npos || rule.size() != 2 * n + 1 ||
      rule.find('>', n + 1) != string::npos)
    return false;
  std::iota(table->begin(), table->end(), 0);
  bool assigned[256] = {};
  for (size_t i = 0; i < n; ++i) {
    const unsigned char from = rule[i], to = rule[n + 1 + i];
    if (from < 33 || from > 126 || to < 33 || to > 126 || assigned[from])
      return false;
    assigned[from] = true;
    (*table)[from] = to;
    // Keep the case of derived AUX spellings unless explicitly overridden.
    if (from >= 'a' && from <= 'z' && to >= 'a' && to <= 'z' &&
        !assigned[from - 'a' + 'A'])
      (*table)[from - 'a' + 'A'] = to - 'a' + 'A';
  }
  return true;
}

}  // namespace

bool AuxiliaryKeyIndex::ReadMapping(Config* config,
                                    const string& group,
                                    string* xlit) {
  xlit->clear();
  vector<BuildResource> resources;
  if (!ReadBuildResources(config, &resources))
    return false;
  for (const auto& resource : resources) {
    if (resource.type != "auxiliary")
      continue;
    auto groups = As<ConfigMap>(resource.definition->Get("aux"));
    if (!groups || !groups->HasKey("$" + group))
      continue;
    if (!resource.definition->HasKey("key_xlit"))
      break;
    auto value = resource.definition->GetValue("key_xlit");
    std::array<unsigned char, 256> mapping;
    if (!value || !ParseMapping(value->str(), &mapping)) {
      LOG(ERROR) << "invalid auxiliary key_xlit for " << resource.name;
      return false;
    }
    *xlit = value->str();
    break;
  }
  return true;
}

string AuxiliaryKeyIndex::Name(const string& group, const string& xlit) {
  return group + "." + std::to_string(Checksum(xlit));
}

void AuxiliaryKeyIndex::Fold(string* code) const {
  for (char& c : *code)
    c = static_cast<char>(mapping_[static_cast<unsigned char>(c)]);
}

bool AuxiliaryKeyIndex::Build(const AuxiliaryDb& db, const string& xlit) {
  if (!ParseMapping(xlit, &mapping_))
    return false;
  map<string, vector<StringId>> groups;
  const auto count = db.code_keys_->NumKeys();
  for (StringId id = 0; id < count; ++id) {
    auto code = db.code_keys_->GetString(id);
    Fold(&code);
    groups[code].push_back(id);
  }
  StringTableBuilder keys;
  for (const auto& group : groups)
    keys.Add(group.first);
  keys.Build();
  const auto bytes = keys.BinarySize();
  const size_t size =
      sizeof(Header) + bytes + (groups.size() + 1 + count) * sizeof(StringId);
  if (bytes > UINT32_MAX || bytes % alignof(StringId) || !Create(size))
    return false;
  auto* h = Allocate<Header>();
  auto* image = Allocate<char>(bytes);
  auto* offsets = Allocate<StringId>(groups.size() + 1);
  auto* originals = Allocate<StringId>(count);
  if (!h || !image || !offsets || !originals)
    return false;
  keys.Dump(image, bytes);
  StringId pos = 0;
  for (StringId i = 0; i < keys.NumKeys(); ++i) {
    const auto& ids = groups.at(keys.GetString(i));
    offsets[i] = pos;
    std::copy(ids.begin(), ids.end(), originals + pos);
    pos += ids.size();
  }
  offsets[keys.NumKeys()] = pos;
  *h = {kVersion,
        db.checksum(),
        Checksum(xlit),
        uint32_t(bytes),
        uint32_t(keys.NumKeys()),
        pos,
        Checksum({image, size - sizeof(Header)}),
        0};
  return Flush();
}

bool AuxiliaryKeyIndex::Load(const AuxiliaryDb& db, const string& xlit) {
  if (!ParseMapping(xlit, &mapping_))
    return false;
  try {
    if (!OpenReadOnly() || file_size() < sizeof(Header))
      return false;
  } catch (const std::exception& e) {
    LOG(WARNING) << "cannot map auxiliary key index: " << e.what();
    return false;
  }
  const auto* h = Find<Header>(0);
  const char* image = address() + sizeof(Header);
  const auto bytes = file_size() - sizeof(Header);
  if (!h || h->version != kVersion || h->db_checksum != db.checksum() ||
      h->layout_checksum != Checksum(xlit) ||
      h->original_count != db.code_keys_->NumKeys() ||
      h->key_count > h->original_count || !h->image_size ||
      h->image_size % alignof(StringId) ||
      h->image_size + (uint64_t(h->key_count) + 1 + h->original_count) *
                          sizeof(StringId) !=
          bytes ||
      h->body_checksum != Checksum({image, bytes}))
    return false;
  offsets_ = reinterpret_cast<const StringId*>(image + h->image_size);
  originals_ = offsets_ + h->key_count + 1;
  if (offsets_[0] || offsets_[h->key_count] != h->original_count ||
      !std::is_sorted(offsets_, originals_) ||
      std::any_of(originals_, originals_ + h->original_count,
                  [h](StringId id) { return id >= h->original_count; }))
    return false;
  try {
    keys_ = std::make_unique<StringTable>(image, h->image_size);
    return keys_->NumKeys() == h->key_count;
  } catch (const marisa::Exception&) {
    return false;
  }
}

bool AuxiliaryKeyIndex::Compile(const string& group,
                                const string& xlit,
                                bool rebuild) {
  auto& service = Service::instance();
  the<ResourceResolver> base(
      service.CreateStagingResourceResolver({"auxiliary_db", "", ".aux.bin"}));
  the<ResourceResolver> target(service.CreateStagingResourceResolver(
      {"auxiliary_key_index", "", kSuffix}));
  AuxiliaryDb db(base->ResolvePath(group));
  if (!db.Load())
    return false;
  const auto file = target->ResolvePath(Name(group, xlit));
  if (!rebuild) {
    AuxiliaryKeyIndex existing(file);
    if (existing.Exists() && existing.Load(db, xlit))
      return true;
  }
  const auto temporary = atomic_file::MakeTemporaryPath(file);
  atomic_file::TemporaryFileGuard guard(temporary);
  AuxiliaryKeyIndex index(temporary);
  if (!index.Build(db, xlit))
    return false;
  index.Close();
  std::error_code ec;
  if (!atomic_file::FlushFileDurably(temporary) ||
      !atomic_file::InstallAtomically(temporary, file, &ec))
    return false;
  guard.Commit();
  return true;
}

the<AuxiliaryKeyIndex> AuxiliaryKeyIndex::Open(const AuxiliaryDb& db,
                                               const string& group,
                                               const string& xlit) {
  the<ResourceResolver> resolver(
      Service::instance().CreateDeployedResourceResolver(
          {"auxiliary_key_index", "", kSuffix}));
  the<AuxiliaryKeyIndex> index(
      new AuxiliaryKeyIndex(resolver->ResolvePath(Name(group, xlit))));
  if (!index->Load(db, xlit)) {
    LOG(ERROR) << "missing or stale auxiliary key index for " << group
               << ", redeploy the schema";
    return nullptr;
  }
  return index;
}

an<AuxiliaryBinding> AuxiliaryBinding::Open(Config* config,
                                            const string& group) {
  string xlit;
  if (!AuxiliaryKeyIndex::ReadMapping(config, group, &xlit))
    return nullptr;
  auto source = New<AuxiliaryBinding>();
  source->db = AuxiliaryDb::OpenShared(group);
  if (!source->db)
    return nullptr;
  if (!xlit.empty()) {
    source->index = AuxiliaryKeyIndex::Open(*source->db, group, xlit);
    if (!source->index)
      return nullptr;
  }
  return source;
}

bool AuxiliaryKeyIndex::HasCode(std::string_view code) const {
  return !code.empty() && keys_->LookupView(code) != kInvalidStringId;
}

void AuxiliaryKeyIndex::PrefixCodeIds(const string& input,
                                      vector<StringId>* ids) const {
  keys_->CommonPrefixMatch(input, ids);
}

void AuxiliaryKeyIndex::LookupPrefixes(
    const AuxiliaryDb& db,
    const vector<StringId>& ids,
    vector<pair<size_t, vector<AuxiliaryCharacter>>>* result,
    const function<bool(const string&)>& accepts) const {
  result->clear();
  for (auto id : ids) {
    vector<AuxiliaryCharacter> matches;
    for (auto i = offsets_[id]; i < offsets_[id + 1]; ++i)
      db.AppendCharacters(originals_[i], accepts, &matches);
    if (matches.empty())
      continue;
    if (offsets_[id + 1] - offsets_[id] > 1 && matches.size() > 1) {
      // Match the compiler's choice for duplicate (character, code) records.
      std::sort(matches.begin(), matches.end(),
                [](const auto& a, const auto& b) {
                  if (a.text != b.text)
                    return a.text < b.text;
                  if (a.type != b.type)
                    return a.type < b.type;
                  return a.credibility > b.credibility;
                });
      matches.erase(std::unique(matches.begin(), matches.end(),
                                [](const auto& a, const auto& b) {
                                  return a.text == b.text;
                                }),
                    matches.end());
    }
    result->emplace_back(keys_->GetString(id).size(), std::move(matches));
  }
}

}  // namespace rime
