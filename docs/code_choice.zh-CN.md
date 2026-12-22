# Prism 公共编码选择（Code Choice）

## 设计原则

编码选择是 Prism 的原生编码收窄能力，与键盘布局、字符类型和编码长度无关。
不声明 keymap，不把数字翻译成字母，不通过去声调猜测拼写，也不维护影子输入。

设 S(k) 为编译后的编码 k 对应的原始 SyllableId 集合。
仅当 S(b) 是 S(a) 的非空严格子集时，b 才是 a 的一个可选编码。
相等集合不产生收窄关系；等价目标编码只保留字典序最小的代表。
标记为共键的输入可先确认到同集合的普通代表，例如九键 `9436`
确认成 `zhen`。确认保留原有读音集合，并在分隔符处固定音节边界。
相同源集合共享关联记录。简拼可以参与索引，含纠错或补全描述符的编码会被跳过。
这不是物理键位关系：任何布局均遵循同一规则，允许不同长度及字符的编码。
例如 986 的音节集合包含 zuo 的全部读音，因此可提供 zuo；同理 xun、yun、zun。
仅有交集而不完全包含的目标不能选中，以免引入新音节。

在 `derive/<pattern>/<replacement>` 或 `xlit/<from>/<to>` 后加 `/shared_key` 可标记产出的拼写。
标记沿后续转写保留，
在构建筛选索引时用于区分输入与点选。带标记的拼写仍参与输入和来源集合，
只有其完整映射都能由普通拼写提供时才能成为筛选目标。
同集合有多个拼写时，从可点选的拼写里选代表。这个标记只在部署期使用。
`derive` 的 `shared_key` 可与 `weak` 或 `abbrev` 在同一字段内用逗号组合，
两种顺序都有效，末尾分隔符可省略。`shared_key,weak` 赋予派生拼写与单独 `weak` 相同的兜底类型和折扣。
`shared_key,abbrev` 保留来源的拼写类型，降低一次权重。两种组合都会加上共键标记。

例如九键方案用 `weak/^([zcs]h).+$/$1/` 从 `zhuang` 派生 `zh`，
再在字母转数字的 `xlit` 上标记 `shared_key`。这样 `94` 是共键输入，
`zh` 可以作为点选目标。若希望 `zh` 本身也作为共键来源，可写
`derive/^([zcs]h).+$/$1/shared_key,weak`。

## 部署算法

`DictCompiler::BuildPrism` 执行 algebra 得到 Script 后，调用 `Prism::Build`。
Script 的键按字典序排列，Darts Trie 的值与键序号（Spelling ID）对应。

1. 将每个合格编码的原始音节转换为整数 ID，排序去重，按集合哈希分组。
2. 对多元素源集合建立 SyllableId → 源集合编号的倒排表（密集 ID 直接寻址）。
3. 每个目标集合选择最短倒排表，筛选可能的超集，再检查基数和 std::includes。
   哈希只用于分组，最终集合包含关系精确验证，不依赖哈希碰撞概率。
4. 按 Script 顺序选择等价集合的代表，生成共享记录和字符串池。
5. 预估 mmap 文件空间后写入所有数据。临时分组、倒排表只在编译期存在。

无映射表、一对一或无严格子集的 Prism 不生成关联数据。普通词库、用户词、
音节图、候选排序及辅助码匹配仍走原有链路。

## Prism 中的编码筛选索引

Prism 元数据用两个 List 保存筛选索引（共 16 字节），分别是
`List<uint32_t> code_choices` 和 `List<char> code_choice_strings`。
List 的 size 是元素数，at 为相对自身地址的 OffsetPtr。
两个 List 均为空表示没有关联，属于已编译的合法状态。

设 N = num_spellings。code_choices 的前 N 个 uint32_t 是密集索引；
0 表示无关联，非零值是同一区域内以 uint32_t 为单位的记录偏移。
记录布局为 [count, string_offset_0, ..., string_offset_(count-1)]。
字符串偏移以字节为单位，从 code_choice_strings 起点计算；字符串以 NUL 结束。
多个源编码可指向同一记录；重复出现的目标字符串只储存一次。
关联数据直接保存在 Prism 内，无独立文件或反向 Trie 枚举。
关联区大小随有效关系数量而变，索引存在时额外使用 4*N 字节的直接寻址表。

内核读取当前版本的 Prism。部署重建版本不匹配的 Prism，并复用有效的 Table 和 Reverse。
切换 Prism 时同时切换关联区。

## C++ 接口

```cpp
bool HasCodeChoices() const;
prism::CodeChoiceView QueryCodeChoices(int spelling_id) const;
prism::CodeChoiceView QueryCodeChoices(std::string_view key) const;
```

返回借用的 mmap 只读视图；调用者可用 size()、empty()、operator[] 访问。
视图仅在所属 Prism 映射有效且未卸载/重新加载期间有效，不能跨部署保存。
传入 Spelling ID 时直接偏移寻址 O(1)；传入字符串时先做一次 Trie 精确查询，
再 O(1) 寻址；遍历返回的 k 个选项需要 O(k) 次访问及字符串长度的读取。

## 前端 C API 契约

```c
Bool (*get_code_choices)(RimeSessionId, RimeCodeChoice**, size_t*);
void (*free_code_choices)(RimeCodeChoice*, size_t);
Bool (*select_code_choice)(RimeSessionId, size_t start, size_t end,
                           const char* replacement);
```

使用 RIME_API_AVAILABLE 检查三个尾部接口。get 返回当前活动段最早未确定的
完整编码选项，start/end 为原始 UTF-8 输入字节区间（end 不包含）。
label 用于显示；replacement 是实际替换文本，可能包含用于保护切分的分隔符。
前端必须复制结果并调用 free，不能自行根据 label 推导 replacement。
选择时提交原快照的区间及 replacement，内核重新验证当前选项，
Context::ReplaceInput 保留已确认前缀及剩余输入、调整光标并只通知刷新一次。
选择不是上屏，不清空后续输入，不额外保存选中标签作为过滤条件。

`get_code_choice_details` 返回当前层的编码：如果一个选项的词库码集合
是同区间另一个可选编码集合的严格子集，本层暂缓返回这个更细的选项。
调用 `select_code_choice` 后重新枚举，下一层由收窄后的实际输入决定。
关系从 Prism 的编译索引中取得，并按当前已启用的模糊拼写和实际参与的内置翻译器复核。
任何参与方引入源编码未覆盖的词库码都会使该选项失效。层级与编码长度、字符及布局无关。

每条 `RimeCodeChoiceDetail` 都携带原始 `choice`，以及可空的
`display_code`。所有参与的内置翻译器合计对应唯一词库码时，使用该词库码作为显示名。
若有两个词库码，且其中仅一个和当前输入码相同（忽略 ASCII 大小写），显示另一个。
其余情况 `display_code` 为空，选项使用原始编码。
前端可以自行选择原始标签或 `display_code`，选中时始终使用同一个
`choice` 的区间和替换文本。释放时调用 `free_code_choice_details`。
旧接口继续返回平铺结果，也适用同一套有效性校验。
两种查询与点选复用当前组字状态的结果。输入、光标、组字或方案设置发生变化时更新。

### 按原码位置查询

`get_code_choice_graph(session, from, &graph)` 返回从 `from` 到光标之间首个可筛选位置的所有选项。起点和每个选项的半开区间 `[start, end)` 都是完整原始输入中的 UTF-8 字节偏移。`editable_start` 是已确认前缀的末端。查询只读，同一组字状态可以任意次查询不同起点。

内核沿筛选关系取最终项。可点选的简拼保留在该层，完整音节继续细分。每个返回节点包含可替换区间、编码、实际替换文本和显示别名。当前文字候选的读音可用于排列该位置的拼写。数据由 `free_code_choice_graph` 成组释放。

方案可在 `speller/code_choice_format` 配置最终项的显示转写。同一区间和分隔边界内的同名项，在 Prism 有一个编码恰好覆盖它们的全部词库码时，合成一个可点选项。分别可选的读音会保留各自的标签。
原码已经覆盖这些读音时，合并项可以通过插入分隔符确认该音节。
无法得到共同读音标签时，同一套转写也可用于显示原始编码。若转换会让可点选的项目同名，则保留原标签。点选仍使用原替换文本和区间。

九键输入 `64` 时，`mi`、`ni` 的替换区间为 `[0, 2)`，`m`、`n`、`o` 的替换区间为 `[0, 1)`。选择 `m` 会得到 `m'4`，从原码位置 2 继续筛选剩余的 `4`。已有分隔符由返回的替换文本和原串共同保留。

通过 `set_input_with_caret(session, input, caret)` 一次提交最终原码和字节光标。对一次替换，原光标在区间末端或之后时，新光标为旧光标减去旧区间的字节长度再加替换文本的字节长度。内核检查 UTF-8 边界、光标范围及已确认前缀，实际变化触发一次正常组字刷新。输入、光标或方案发生外部变化时，前端应校验自己的快照，失效的区间需重新查询。

中英混输时，带大写的编码由分隔符闭合，而且它是对应小写码在当前脚本 Prism 中的筛选项，
英文词源让出该区间。末尾斜杠用于确认英文。

前端可在会话初始化时调用 `prepare_code_choice_layers(session_id)`。
该调用显式启用内存缓存，并为当前方案已启用的翻译器预备分层数据和显示别名。
切换方案、Prism 或模糊音设置后，启用过的会话会在切换阶段重新准备。
相同 Prism、相同模糊音组合的活跃翻译器共享数据。未启用模糊拼写时，相同词库码集合共享同一层记录。
映射重建后不会使用旧层缓存。普通输入只读取准备好的层级。
从未调用准备接口的会话不会初始化该缓存，旧查询接口及已有 Prism 文件继续兼容。

桌面或移动前端可通过 `prewarm_schema_with_code_choices` 显式将编码层级加入空闲资源预热。
使用已保存的方案、Prism 及模糊音设置，只映射和保留只读资源，预热不创建会话或打开 UserDB。
会话随后调用 `prepare_code_choice_layers`，共享仍保留且匹配当前设置的预热数据。
可使用 `prewarm_schema_interruptible` 通过回调取消空闲预热。取消时返回失败和空资源列表，未完成的缓存不会发布。
`prewarm_schema` 只准备一般资源。释放预热资源或重新部署时也释放预热持有的缓存。

脚本翻译器使用原生音节图确定可选择范围；形码翻译器查询完整编码。
查询时继续扫描同一起点的较短完整音节边，将新增选项按输入区间从长到短追加
到已有选项之后。同一区间仍按实际编码排列。各区间沿用当前 Prism 的严格子集规则，
点选只替换该区间。
不完整音节、歧义辅助码及 canonicalize 重排当前未提供选择能力。
索引只包含实际编入 Prism 的编码，不为 UserDB 独有编码推导新关系。

## 回归验证

test/prism_test.cc：严格子集、交集拒绝、等价集合、不同长度、共享源、
无关联、持久化读取以及拒绝旧格式；test/code_choice_test.cc：原始输入替换、
光标与尾部保留、通知次数。Android 需用 EVO SDK 的真实部署与 JNI 选择验证，
不能将旧 SDK 返回空选项视为测试通过。
