# 后置辅码与反查筛选

在拼音后输入反引号，再输入辅码、声调或反查编码。例如 `nihao` 后接反引号和 `rn`，能按「你」的 `rx` 和「好」的 `nz` 取首码筛出「你好」。

## 方案接入

在 `engine/segmentors` 中把 `auxiliary_suffix_segmentor` 放在 `abc_segmentor` 前。若方案也使用开头的反引号反查，把 `matcher` 放在两者前。让 `speller/alphabet` 接收触发符及后续编码。

把以下内容并入方案已有的配置。

```yaml
auxiliary_suffix_segmentor:
  trigger: "`"

translator:
  auxiliary_suffix:
    data_source: [aux, db]
    lookup: [wanxiang_reverse]
```

- `aux` 使用当前脚本翻译器的 `translator/aux`，包括运行时选中的辅码资源。支持整码和跨字取首码。例如 `rn` 可以匹配一个字的 `rn`，也可以匹配两个字的 `r | n`。
- `db` 使用 `lookup` 列出的反查配置。这里的 `wanxiang_reverse` 是方案中的配置名，填写哪个名字就用哪一节的 `dictionary`、`prism`、分词和补全规则。反引号后的 `hsp` 等编码整串交给这一路查找。已有的 `reverse_lookup_translator@wanxiang_reverse` 也使用同样的配置。
- 候选消耗等长的拼音时，`data_source` 越靠前越优先。例如写成 `[db, aux]`，同长度的反查命中排在辅码命中前。只需一路时可以写 `[aux]` 或 `[db]`。

已有 Lua 方案把这两项写在 `wanxiang_lookup` 下时，可以用以下写法让两处引用同一份设置。

```yaml
translator:
  auxiliary_suffix:
    data_source: {__include: wanxiang_lookup/data_source}
    lookup: {__include: wanxiang_lookup/lookup}
```

方案的拼音 Prism 有声调转写时，也可以输入 `sd9ch0` 或纯声调 `80`。声调按原拼音的 Prism 校验。比如万象以 `7890` 表示一至四声，`80` 能筛出二声接四声的两音节候选。纯声调能覆盖整串拼音时，每个音节对应一个声调，不能再跳过中间或末尾的字。声调只覆盖部分拼音时，按顺序在词句中找匹配位置。

## 词条和组句如何筛选

固定词库和用户词库都可以按词条的文字和实际读音筛选。两种规则的作用范围不同。

| 规则 | 固定词库单字 | 固定词库多字词 | 用户词 |
| --- | --- | --- | --- |
| 字符集 | 检查汉字是否在集合内 | 保留原词 | 保留原词 |
| 后置筛选 | 核对筛选条件 | 检查词内的字或整词 | 与固定词库相同 |

例如小字集排除了单字「妳」，原有的「妳好」仍能用。用反查编码查到「妳」时，可以筛出「妳好」，单字「妳」仍受字集限制。反查调用 `ReverseLookupTranslator::LookupCode()`。反查返回的单字可在词中命中，返回的多字词按整词匹配。

整词在用户词调频和手排之前筛选。组句使用同一套条件，每条路径记录已经匹配了多少筛选码。只有满足全部条件的路径才能成为整句。例如 `rn` 既可在「你好」词条内命中，也可由「你」和「好」各匹配一个字母。每一步先筛选，再按 `max_homophones` 取同音词。未指定的部分由原有组句算法打分。选定后消耗本次后置编码，按选中的真实词条和读音学习。

`max_sentences: 1` 时，如果筛选码能在不同字位命中，最多额外保留一个整句。假设「有」和「友」的辅码都以 `u` 开头，输入 `youpengyou` 后接反引号和 `u`，可以同时看到「又朋友」和「有朋友」。前者命中末字，后者命中首字。只改变词的切分、命中字位相同的路径共用一个名额。整词候选仍按原有词库顺序参与排序。
