# 前端接入与扩展 API

公共接口以 [rime_api.h](../src/rime_api.h) 为准。前端负责 UI、输入事件及设备资源调度，内核负责候选操作、方案语义、部署和资源解析。

## 配置职责

| 配置 | 当前接入方式 |
| --- | --- |
| `switches` | 传统配置 API 读取菜单定义，get_option 读取运行时状态 |
| `switcher/save_options` | 已废弃。普通开关通过 select_switch 按方案记忆，set_option 仅改变运行时状态 |
| `switcher/fix_schema_list_order` | 传统配置；下一会话的实际初始方案通过 get_initial_schema 获取 |
| `translator/dictionary`、`translator/prism`、`prisms`、`build` | 内核资源工厂解释；前端不推导编译文件名 |
| `grammar/language` | 模型插件解析；预热返回实际映射文件路径 |
| `contextual_code/rules` | 内核按光标前文和未确认原码处理指定字符，前端照常发送按键 |
| 候选编辑 | 通过 edit_candidate 直接调用内核的候选编辑动作 |
| `runtime_settings` | 使用 get_settings / get_setting / select_setting，无需解析配置组 |

配置编辑器读写 YAML 不属于运行时语义推导。

## 扩展接口索引

| 接口 | 用途 |
| --- | --- |
| get_candidate_preview / free_candidate_preview | 当前高亮候选的提交预览；初始化结果结构并成对释放 |
| get_code_choices / free_code_choices | 枚举首个未确认编码的选项；数组由内核分配，start/end 为原始输入字节偏移，end 不包含 |
| select_code_choice | 校验当前有效范围并选择编码 |
| get_code_choice_graph / free_code_choice_graph | 按原码字节起点取得首个可选位置的拼写、区间、替换文本和细分关系 |
| set_input_with_caret | 原子提交完整原码和 UTF-8 字节光标，保留已确认前缀 |
| get_type_option | 获取指定方案、类型组的当前或已保存选择 |
| get_type_options / free_type_options | 枚举 option、label、selected，保持方案定义顺序 |
| select_type_option | 选择并保存独立的方案类型组；可在无活动会话时保存 |
| edit_candidate | 通过候选索引查询可用操作或执行操作，支持全局索引和当前页索引 |
| get_deployment_result / free_deployment_result | 获取并释放最近方案部署结果；不是运行时完整性认证 |
| deployment_has_other_failure | 独立维护任务失败或结果未知时返回 true |
| get_initial_schema | 获取下次会话的初始方案，无需创建会话 |
| prewarm_schema / free_string_list | 无活动会话时准备只读资源，返回实际映射路径；空方案 ID 使用初始方案。路径列表由内核分配并成对释放 |
| release_prewarm | 释放临时资源持有；不强制回收操作系统页缓存 |
| select_switch | 主动选择普通开关；reset 不保存，无 reset 按方案保存；单选组选择 true，false 不取消整组；未声明的选项返回 false |

预热及部署细节见 [部署文档](deployment.zh-CN.md)，编码选择见 [编码选择文档](code_choice.zh-CN.md)。

## 候选长按与手动排序

长按时，用同一个会话、候选索引和分页方式调用 `edit_candidate`。前端只展示返回真的操作。输入、翻页或切换会话后应丢弃旧菜单。查询不会选词、移动高亮或写入用户词典，执行时内核会再次检查目标。

| 查询 | 执行 | 含义 |
| --- | --- | --- |
| `can_manual_up` | `manual_up` | 与前一个可交换的词对调 |
| `can_manual_down` | `manual_down` | 与后一个可交换的词对调 |
| `can_manual_delete` | `manual_delete` | 取消该词的手动位置，保留学习记录 |
| `can_auto_delete` | `auto_delete` | 请求重置自动调频，实际效果取决于学习记录 |

同一个脚本翻译器下，覆盖相同输入范围的中文词和英文整词共享显示顺序，按词典编码分别保存到各自的用户词库。通常只写入被移动的词。如果相邻词已手动固定在目标位置，则同时交换它的位置。相邻项是固定混合词、临时组句、补全、纠错或滤镜插入的简码时，不能与它交换。

手排到第一的词在组句时获得略高于同段原首词的临时词权，学习次数不变。以「拟好」为例，没有模型时它可以与后面的「好」组成「拟好好」。模型支持「你好好」时，原来的组句搜索仍能选出「你好好」。单独输入相同编码时，「拟好」仍排第一。

## 公共 C ABI 长期约束

- 允许扩展 API，原则上不得破坏现有公共 C ABI。
- 新函数追加到 RimeApi 末尾，不改变既有函数槽位、签名或结构体布局；废弃接口保留槽位。
- 扩展数据优先使用独立结构体及配套释放函数；不得扩大已有非版本化结构体。
- 前端编译时使用对应特性宏，运行时使用 RIME_API_AVAILABLE 检查函数可用性；不得仅凭引擎名称认定功能。
- 内核重构、上游同步、第三方代码移植及发布前检查公共 C ABI。确需破坏时先说明原因、影响与迁移方案。
- 公共 C ABI 兼容不代表内部 C++ 插件 ABI 或数据格式兼容。

## 上下文字符处理

在 `engine/processors` 中将 `contextual_code` 放在 `recognizer`、快捷键处理器之后，`speller` 和 `punctuator` 之前。在方案顶层的 `contextual_code/rules` 中配置按键和对应的输出。

```yaml
contextual_code:
  rules:
    - {accept: ':', before: ['http', 'https', 'ftp'], output: '://'}
    - accept: '.'
      before: ['@qq', '@vip.qq', '@gmail', '@163']
      output: '.'
      direct_suffixes: [com, cn]
```

输入 `@` 后仍可打字选「群主」。如果 `qq` 还在组合，空格照常选词，按句号键才提交原码 `qq.`。如果 `@qq` 已上屏，句号键只提交 `.`。整串仍在组合的邮箱继续由 `recognizer` 处理。

- `accept` 是一个可打印的 ASCII 字符，可以是字母、数字或标点。按顺序使用第一条命中规则的 `output`，未命中时继续正常处理。
- `before` 数组按字面后缀匹配，忽略 ASCII 字母大小写。单个字符串按正则表达式匹配。匹配必须止于光标，覆盖全部未确认原码和至少一部分已上屏的前文。
- 可选的 `direct_suffixes` 让后续按键在匹配时逐个按原样上屏。上例中打完 `com` 或 `cn` 即可接着输入中文，此时空格会输入空格。中途打错时，不匹配的键照常处理，已上屏的字母可用退格删除。去掉这一行即可保留句号转换、关闭后缀直输。

前端通过 `set_editor_context` 提供组合区外的光标前文。已知行首或存在选区时不会借用历史。前文未知时只回看当前会话连续上屏的记录，最多 256 字节。未报告光标位置的前端无法辨认应用内的粘贴和鼠标移光标等外部编辑。

动态键帽仍用 `get_property` 查询 `contextual_punctuation/.`，末尾的 `.` 可换成其他已配置的按键。这个只读属性返回当前按键的输出，不含未确认原码。未命中、旧内核不支持或缓冲区不足时沿用原键帽。查询不会模拟按键、触发属性通知或改变候选和提交历史，实际按键仍走正常处理顺序。

符号盘或剪贴板可以直接向编辑器写入 `@`。在下次查询或按键前，通过 `set_editor_context` 更新前文即可。不要把已上屏的文字重发为按键。切换编辑器、手动移动光标或外部改写文本后，应更新上下文标识并丢弃过期的异步读取结果。

## 普通开关记忆

`switcher/save_options` 已废弃，普通开关由方案的 `switches` 定义。初始化时有效 reset 优先，否则恢复 `var/schema_options/<schema_id>/<option>`；缺少记忆时布尔默认 false，单选组默认第一项。不读取旧的全局 `var/option` 数据。单选组整组保存。临时 set_option、快捷键及 inline ASCII 不触发记忆。前端应在用户明确选择时调用 select_switch；类型组仍使用独立接口。不同方案切换时清理旧方案普通开关并在构建组件前恢复目标方案。

Lua 插件的 `Switcher:select_switch` 与 C API `select_switch` 使用相同的内核持久化规则。

## 方案运行时类型设置

方案在 `runtime_settings` 声明变量，支持 `boolean`、`single` 和 `multiple`。变量名由方案自定。

```yaml
runtime_settings:
  input_types:
    type: prism
    mode: single
    default: $pinyin
    values:
      - {value: $pinyin, label: 全拼}
      - {value: $zrm, label: 自然码}
  feature:
    mode: boolean
    default: false
  categories:
    mode: multiple
    values: [{value: a, label: A}, {value: b, label: B}]
    default: []
translator:
  enable_correction: ${feature}
  prism: ${input_types}
```

`translator/enable_correction` 可直接写 `true` 或 `false`，也可引用变量 `${feature}`。会话的 `Config` 用现有的 `GetBool`、`GetInt`、`GetDouble`、`GetString` 或 `GetList` 读取所选值，列表和映射中的值也可引用变量。引用须占用整个 YAML 值。未声明的变量按缺失值处理。`build`、`runtime_settings` 声明和通过 `schema_open` 打开的方案配置保留原始值。

`get_settings` 枚举组 ID，`get_setting` 返回模式、候选值、标签和选中状态，`select_setting` 校验并整组替换选中值列表。布尔值用 `true` 或 `false` 字符串传递，持久化为 YAML 布尔值。单选保存一个值，多选保存列表，允许保存空列表。选择按方案写入 `var/type_groups/<schema>/<group>`。切换时，内核更新当前会话，重建需要重新读取设置的组件，刷新候选并发出 `setting/group` 通知。现有单选 C ABI 槽位委托给同一设置接口。普通开关继续使用 `get_option`、`set_option` 和 `select_switch`，其记忆由方案的 `reset` 定义。

`get_settings` 成功时允许返回空表，读取失败返回 `False`，前端可提示重试。设置校验、资源准备或保存失败时保留旧选择。保存使用同目录临时文件，写入完成后原子替换 `user.yaml`。切换时保留已选候选，重新生成未确认部分。

组件运行中的设置请求会延后到组件调用结束。回调中的成功返回表示请求已进入队列，新的取值在应用完成后可读。

`translator/dictionary` 可引用 `type: dictionary` 单选设置，取值用 `$词典名` 指向 `build` 中的声明。`translator/charset` 可引用单选设置，取值为字集策略名称。部署时会检查各个选项及词典对应的 Prism。

模糊音可填写模糊组 ID 列表或引用多选变量。`get_setting_info` 返回变量显示名称及 `fixed` 状态，`fixed` 优先于用户保存值。
