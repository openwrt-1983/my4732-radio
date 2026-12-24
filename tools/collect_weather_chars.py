# -*- coding: utf-8 -*-
"""收集日历天气功能新增的汉字/非 ASCII 符号 → 并入 gen_fonts.sh CHARS（幂等）。

来源三块：
  1. 新代码字符串字面量（lib/Weather lib/WeatherUI lib/LunarCal）
  2. API 运行时词表（天气类型/风向/空气质量/京津冀城市名——子集字库必须覆盖）
  3. 农历词汇（月名/日名/节气/节日——LunarCal 全部输出）
运行：python tools/collect_weather_chars.py
"""
import io
import os
import re

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
GEN_FONTS = os.path.join(ROOT, "tools", "gen_fonts.sh")

# API 运行时词表（itboy/中国天气网 类型全集 + 风向 + 空气质量 + 京津冀城市）
API_VOCAB = (
    "晴多云阴阵雨雷伴有冰雹小雨中大雨暴特大夹雪冻沙尘暴浮扬强雾浓轻特湿度优"
    "良轻度污染中重严无持续风向东北西南北燕郊三河大厂香河固安永清霸州文安大城"
    "涿州定兴高碑店徐水清苑望都易县曲阳蠡县顺平博野涞涿怀来赤城沽源尚义蔚阳原"
    "围场丰宁平泉宽城兴隆滦平隆化双桥鹰手营子下花园桥东西安宣化下花园"
    "石家庄唐山秦皇岛邯郸邢保定张家口承沧衡廊坊"
    "北京天津市河北"
)

# 全国行政区划词表（v1.3 顶栏显示城市名：cityInfo.city 为运行时字符串，
# 静态子集字库必须预置全部可能出现的字——互审 P0-2；运行时另有 lv_font 字形守卫兜底）
CITY_VOCAB = (
    "北京上海天津重庆"
    "石家庄唐山秦皇岛邯郸邢台保定张家口承德沧州廊坊衡水"
    "太原大同阳泉长治晋城朔州晋中运城忻州临汾吕梁"
    "呼和浩特包头乌海赤峰通辽鄂尔多斯呼伦贝尔巴彦淖尔乌兰察布兴安锡林郭勒阿拉善"
    "沈阳大连鞍山抚顺本溪丹东锦州营口阜新辽阳盘锦铁岭朝阳葫芦岛"
    "长春吉林四平辽源通化白山松原白城延边"
    "哈尔滨齐齐哈尔鸡西鹤岗双鸭山大庆伊春佳木斯七台河牡丹江黑河绥化大兴安岭"
    "南京无锡徐州常州苏州南通连云港淮安盐城扬州镇江泰州宿迁"
    "杭州宁波温州嘉兴湖州绍兴金华衢州舟山台州丽水"
    "合肥芜湖蚌埠淮南马鞍山淮北铜陵安庆黄山滁州阜阳宿州六安亳州池州宣城"
    "福州厦门莆田三明泉州漳州南平龙岩宁德"
    "南昌景德镇萍乡九江新余鹰潭赣州吉安宜春抚州上饶"
    "济南青岛淄博枣庄东营烟台潍坊济宁泰安威海日照临沂德州聊城滨州菏泽"
    "郑州开封洛阳平顶山安阳鹤壁新乡焦作濮阳许昌漯河三门峡南阳商丘信阳周口驻马店济源"
    "武汉黄石十堰宜昌襄阳鄂州荆门孝感荆州黄冈咸宁随州恩施仙桃潜江天门神农架"
    "长沙株洲湘潭衡阳邵阳岳阳常德张家界益阳郴州永州怀化娄底湘西"
    "广州韶关深圳珠海汕头佛山江门湛江茂名肇庆惠州梅州汕尾河源阳江清远东莞中山潮州揭阳云浮"
    "南宁柳州桂林梧州北海防城港钦州贵港玉林百色贺州河池来宾崇左"
    "三亚三沙儋州五指山文昌琼海万宁东方定安屯昌澄迈临高白沙昌江乐东陵水保亭琼中"
    "成都自贡攀枝花泸州德阳绵阳广元遂宁内江乐山南充眉山宜宾广安达州雅安巴中资阳阿坝甘孜凉山"
    "贵阳六盘水遵义安顺毕节铜仁黔西南黔东南黔南"
    "昆明曲靖玉溪保山昭通丽江普洱临沧楚雄红河文山西双版纳大理德宏怒江迪庆"
    "拉萨日喀则昌都林芝那曲阿里"
    "西安铜川宝鸡咸阳渭南延安汉中榆林安康商洛"
    "兰州嘉峪关金昌白银天水武威张掖平凉酒泉庆阳定西陇南临夏甘南"
    "西宁海东海北海西黄南果洛玉树"
    "银川石嘴山吴忠固原中卫"
    "乌鲁木齐克拉玛依吐鲁番哈密昌吉博尔塔拉巴音郭楞阿克苏克孜勒苏喀什和田伊犁塔城阿勒泰石河子阿拉尔图木舒克五家渠双河可克达拉昆玉"
    "香港澳门台北高雄基隆台中新竹嘉义台南花莲"
    "市县州区盟旗"
)

# 农历词汇（LunarCal.h/.cpp 全部输出）
LUNAR_VOCAB = (
    "正二十三四五六七八九冬腊月闰初廿三十"
    "小寒大立春雨水惊蛰分清谷夏满芒至暑处暑白露秋霜降冬雪"
    "元旦节元宵劳动端午七夕中重阳腊八国庆除夕"
)

FILES = [
    r"lib\Weather\WeatherParse.cpp",
    r"lib\Weather\Weather.cpp",
    r"lib\WeatherUI\WeatherUI.cpp",
    r"lib\LunarCal\LunarCal.cpp",
]

def main():
    chars = set(API_VOCAB) | set(LUNAR_VOCAB) | set(CITY_VOCAB)
    for rel in FILES:
        p = os.path.join(ROOT, rel)
        if not os.path.isfile(p):
            continue
        s = io.open(p, encoding="utf-8").read()
        # 字符串字面量与注释里的非 ASCII（注释字也收，宁可多勿缺字）
        chars.update(c for c in s if ord(c) > 0x7F)
    chars = {c for c in chars if not c.isspace()}

    s = io.open(GEN_FONTS, encoding="utf-8").read()
    m = re.search(r'CHARS="([^"]*)"', s)
    if not m:
        print("[ERR] gen_fonts.sh 无 CHARS 字面量")
        return 1
    existing = m.group(1)
    add = "".join(sorted(c for c in chars if c not in existing))
    if not add:
        print("[OK] 无需新增（现集已覆盖）")
        return 0
    s = s.replace('CHARS="{}"'.format(existing), 'CHARS="{}{}"'.format(existing, add), 1)
    io.open(GEN_FONTS, "w", encoding="utf-8", newline="\n").write(s)
    print("[OK] CHARS 追加 %d 字：%s" % (len(add), add))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
