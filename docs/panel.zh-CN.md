# EVO 输入面板

一个输入会话同时维护编辑文本、提示、辅助候选和主候选。编辑文本的光标和选区只计算 UTF-8 编辑文本的字节。请勿把提示放在候选的 `preedit` 或用制表符拼接。已有的 `Segment.prompt` 在提示列表中以 `segment` 为来源单独显示。

## 用一张表生成辅助候选

在方案的 `build` 中声明资源，在 `engine/filters` 中加入 `rewriter@shortcuts`。下面是最小配置片段。

```yaml
build:
  $shortcuts:
    type: rewrite
    files: [data/shortcuts.txt]
engine:
  filters:
    - rewriter@shortcuts
shortcuts:
  data: $shortcuts
  mode: lookup
  option: true
  match_source: input
  output: aux_menu
  fallback_to_main: true
  candidate_type: shortcut
```

数据文件使用 UTF-8。每行用 Tab 分隔键、正文和可选的分类注释。重复键的不同值按文件顺序成为独立候选。

```text
wss	我是谁
wss	我试试
wss	我说说
```

- `match_source: input` 匹配当前分段的原始编码。共键方案可在构建资源上设置 `key_xlit`。
- `match_source: candidate` 匹配主菜单当前高亮候选的正文。换高亮后重新查询，不递归查询生成的辅助项。
- `match_source: [input, candidate]` 在辅助区先查编码，没有可用值才查高亮候选。两类数据都要显示时使用两个命名空间。
- `output: menu` 走普通候选链。`aux_menu` 保留独立列表，相同正文且起止范围相同的项只显示一次。`tips` 以命名空间为来源显示首条消息，不占候选编号。
- `fallback_to_main: true` 允许主列表为空时把该来源的候选转入主菜单。关闭时，只有辅助项也能用空格或数字选择。没有启用面板的客户端可通过该选项保留旧菜单插入方式，沿用 `insert_position`、`insert_count`、`promote_on_types`。
- `option` 可使用方案开关名。`exclude_settings: {input_types: $pinyin}` 可排除指定的运行时配置。`disabled_types: [表情]` 排除第三列为「表情」的值。
- 跟随高亮词的表情由 `lookup` 输出到 `aux_menu`。设置 `option: true` 后常开。
- 点击表情库按钮才读取 `punctuator/emoji`，和 `full_shape`、`half_shape` 同级。每组包含 `name` 和 `symbols` 字符串列表。分类顺序跟随配置，组内去重，忽略空组。

```yaml
punctuator:
  emoji:
    - name: 笑脸
      symbols: ["😀", "😁"]
    - name: 手势
      symbols: ["👋", "👍"]
```

表情库使用展开主候选区，一页三行，每行八项。只有一行的宿主在配置面板时加上 `RIME_PANEL_EMOJI_SINGLE_ROW`，每页显示八项。快照中的 `emoji_groups` 保存分类名，`emoji_group` 是当前分类的下标。页起点和候选索引在当前分类内从零开始。`page_start > 0` 或 `emoji_group > 0` 时可以向前翻页，`has_next` 同时考虑本组和后续分类。客户端发送 `RIME_PANEL_EMOJI_GROUP` 跳转到指定分类的第一页，按快照中的 `action` 和 `index` 选择表情。打开时保留原组合，普通候选接口和展开区只返回当前表情页。按 Esc、收起或再次点击表情图标恢复原候选页、高亮和辅助项。选中时只提交该表情，清空整段编码，包括已选前缀和光标以后的编码。

## 翻译器、滤镜和 Lua

原生组件可通过 `context->panel().Publish(source, items, fallback, generation)` 发布一组真实的 `an<Candidate>`。在本轮组合创建时取得 `generation()`。同名来源替换旧列表，空列表撤销。候选必须从当前分段的起点开始，终点不能超过分段。候选依赖当前高亮时使用 `OnHighlight`，回调只保留需要的资源，避免捕获可能已销毁的组件。不要在准备菜单时直接选择候选。

```lua
local ctx = env.engine.context
if ctx.panel_enabled then
  local gen = ctx.panel_generation
  ctx:set_tip("date", "无效日期", "error", 100, gen)
  -- 日期合法后只撤销自己的消息
  ctx:clear_tip("date", gen)
  local words = {
    Candidate("shortcut", seg.start, seg._end, "我是谁", ""),
    Candidate("shortcut", seg.start, seg._end, "我试试", "")
  }
  ctx:set_aux_candidates("my_shortcuts", words, false, gen)
end
```

`ctx:get_tips()` 返回按严重程度和优先级稳定排序的提示，`ctx:get_aux_candidates()` 返回可见候选对象。Lua 表从 1 开始，`ctx:select_aux_candidate(index, revision)` 接受从 0 开始的索引。延迟操作应在显示候选时记下 `ctx.panel_revision`。

选中辅助项时由内核将原候选交给正常选择流程，保留读音、语言、作用范围和选择通知。带词典信息的候选依原学习策略处理。文本复写结果使用 `SimpleCandidate`，不会凭显示文本生成读音或写入手排。临时辅助焦点下禁止修改主候选排序。

## 前端调用顺序

1. 检查头文件 `RIME_EVO_PANEL` 和运行时 `RIME_API_AVAILABLE(api, panel_action)`。每个会话调用 `configure_panel(id, RIME_PANEL_ENABLED | RIME_PANEL_SHORTCUTS)`。无法可靠区分左右修饰键时仅传 `RIME_PANEL_ENABLED`。传 0 退出。
2. 通过 `get_panel_snapshot(id)` 读取独立快照，使用完调用 `free_panel_snapshot(snapshot)`。字符串和数组由快照持有。旧客户端可继续使用原有的 Context 和 Menu 接口。
3. 同时保存 `session_id`、`revision`、候选的 `action` 和 `index`。点击时把原值交给 `panel_action`，失败后刷新，禁止套用新列表重试。主候选使用绝对索引，辅助候选独立编号。只显示快照允许的操作。
4. 失焦时发送 `RIME_PANEL_RESET`。更换会话或方案后重新配置。不要自行粘贴候选文案。按键和鼠标动作都从正常提交接口读取上屏结果。

左 Alt 或左 Option 按住时冻结辅助列表，松开恢复。修饰键加数字选择辅助项，加下或上展开或收起。展开沿用主菜单，容量为三行，数字作用于高亮所在行。Esc 依次退出表情库、临时焦点和展开状态。方案原有的手排、音节移动等快捷键仍由原处理链处理。
