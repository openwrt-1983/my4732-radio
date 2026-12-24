package local.myradio.rc;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebSettings;
import android.webkit.WebStorage;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * MyRadio 遥控 APK 壳（2026-11-15 立项；2026-11-18 空白页修复版 v1.1）。
 * 纯容器：单 WebView 加载 RC 页面活站（NAS 公网 /rc/），页面更新零发版。
 *
 * 2026-11-18 用户报障「第一次能正常打开，之后大概率空白且不能刷新」根因与对策：
 * ① 旧实现 saveState/restoreState 恢复：进程被系统回收后 restoreState 常恢复出
 *    空白渲染（WebView 渲染进程已死），且无兜底加载 → **改为一律 loadUrl**（页面是
 *    固定 URL 的 SPA，恢复状态本就无意义）；
 * ② 旧实现无任何加载失败处理：NAS/网络一次抖动=白屏且没有任何重试入口 → 新增
 *    WebViewClient 错误回调（主框架网络错/HTTP 错）+ 加载超时看门狗（12s），
 *    自动重试 2 次后显示深色错误面板 + 「重试」按钮；
 * ③ 页面可能"加载成功但脚本没跑/拿到非本页内容"（旧缓存页、代理页、半包）→
 *    onPageFinished 后用页面标记 `body.rc-app` 校验，不通过同样进错误面板；
 * ④ WebView 背景设成页面同色深灰，消除启动白闪。
 *
 * 构建坑（2026-11-18 实锤）：build-tools 34 的 d8（R8 8.2.2）打在 **匿名内部类**
 * （javac 21 --release 11，inner_name_index=0）上必崩 NPE（graph.u2.<init>）。
 * 本文件因此**禁止匿名内部类**：一律用具名静态嵌套类（d8 实测通过）。
 */
public class MainActivity extends Activity implements View.OnClickListener {
    private static final String HOME_URL = "http://ieomkg.myds.me:20001/rc/index.html";
    private static final long LOAD_TIMEOUT_MS = 12000;
    private static final int AUTO_RETRY_MAX = 2;
    private static final int RETRY_DELAY_MS = 3000;
    private static final int COLOR_BG = 0xFF131110;

    private FrameLayout root;
    private WebView web;
    private LinearLayout errPanel;
    private TextView errText;
    private Button retryBtn;
    private Button clearBtn;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private boolean pageOk = false;       /* 本页已通过标记校验 */
    private boolean loadHadError = false; /* 本次加载已报错（防 onPageFinished 误差） */
    private int autoRetries = 0;
    private boolean errShown = false;
    private Watchdog watchdog;
    private RetryLoad retryTask;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        root = new FrameLayout(this);
        root.setBackgroundColor(COLOR_BG);

        web = createWebView();
        root.addView(web, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        errPanel = new LinearLayout(this);
        errPanel.setOrientation(LinearLayout.VERTICAL);
        errPanel.setGravity(Gravity.CENTER);
        errPanel.setBackgroundColor(COLOR_BG);
        errPanel.setVisibility(LinearLayout.GONE);
        errText = new TextView(this);
        errText.setTextColor(0xFFE8E2D5);
        errText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        errText.setGravity(Gravity.CENTER);
        errText.setPadding(48, 0, 48, 28);
        errPanel.addView(errText, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        retryBtn = new Button(this);
        retryBtn.setText("重试");
        retryBtn.setOnClickListener(this);
        errPanel.addView(retryBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        /* 兜底恢复：WebView 存储/缓存异常（旧版本残留、localStorage 损坏）时，
         * 页面脚本可能起不来；给一条「清除缓存重载」的自救路径（会清设备记忆）。 */
        clearBtn = new Button(this);
        clearBtn.setText("清除缓存重载");
        clearBtn.setOnClickListener(this);
        errPanel.addView(clearBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(errPanel, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        setContentView(root);
        /* 不恢复 savedInstanceState：一律重新加载（SPA 固定 URL；避免进程回收后
         * restoreState 恢复出空白渲染且无兜底） */
        loadHome();
    }

    @Override
    public void onClick(View v) {
        if (v == retryBtn) {
            autoRetries = 0;
            loadHome();
        } else if (v == clearBtn) {
            /* 清除 WebView 缓存/表单/localStorage 后重载（页面脚本起不来时的自救） */
            WebStorage.getInstance().deleteAllData();
            if (web != null) {
                web.clearCache(true);
                web.clearFormData();
            }
            if (errText != null) errText.setText("已清除缓存，正在重新加载…");
            autoRetries = 0;
            loadHome();
        }
    }

    /** WebView 构造集中单点（渲染进程崩溃后需重建，见 onRenderProcessGone） */
    private WebView createWebView() {
        WebView w = new WebView(this);
        w.setBackgroundColor(COLOR_BG);
        WebSettings s = w.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true); /* localStorage：设备记忆/状态缓存/版本戳全依赖 */
        s.setUseWideViewPort(true);
        s.setLoadWithOverviewMode(true);
        s.setMixedContentMode(WebSettings.MIXED_CONTENT_ALWAYS_ALLOW);
        s.setCacheMode(WebSettings.LOAD_DEFAULT);
        w.setWebViewClient(new ShellClient(this));
        w.setWebChromeClient(new WebChromeClient());
        return w;
    }

    /** 渲染进程崩溃/被系统回收（App 在后台时最常见）：旧 WebView 永久空白且不能刷新。
     *  这是用户报障「进去后大概率空白」的第二条根因——必须销毁重建并重新加载。 */
    void rebuildAfterRenderGone(WebView dead) {
        if (dead == null || dead != web) return; /* 重建后才到的旧实例回调：忽略 */
        ViewGroup parent = (ViewGroup) dead.getParent();
        if (parent != null) parent.removeView(dead);
        dead.destroy();
        pageOk = false;
        loadHadError = false;
        autoRetries = 0;
        cancelWatchdog();
        cancelRetry();
        hideError();
        web = createWebView();
        root.addView(web, 0, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        web.loadUrl(HOME_URL);
        armWatchdog();
    }

    private void loadHome() {
        pageOk = false;
        loadHadError = false;
        cancelRetry();
        hideError();
        web.loadUrl(HOME_URL);
        armWatchdog();
    }

    /* ---- 看门狗（具名嵌套 Runnable：匿名类会触发 d8 NPE，见类注释） ---- */
    private void armWatchdog() {
        cancelWatchdog();
        watchdog = new Watchdog(this);
        ui.postDelayed(watchdog, LOAD_TIMEOUT_MS);
    }

    private void cancelWatchdog() {
        if (watchdog != null) {
            ui.removeCallbacks(watchdog);
            watchdog = null;
        }
    }

    private void cancelRetry() {
        if (retryTask != null) {
            ui.removeCallbacks(retryTask);
            retryTask = null;
        }
    }

    private void onWatchdog() {
        if (!pageOk) onMainError("加载超时：网络较慢或站点暂不可达");
    }

    private void retryNow() {
        retryTask = null;
        if (!pageOk) {
            loadHadError = false;
            hideError();
            web.loadUrl(HOME_URL);
            armWatchdog();
        }
    }

    /** 主框架级失败：自动重试 2 次（3s 间隔），仍失败显示错误面板+重试钮 */
    private void onMainError(String msg) {
        if (pageOk) return;
        loadHadError = true;
        cancelWatchdog();
        if (autoRetries < AUTO_RETRY_MAX) {
            autoRetries++;
            showError(msg + "\n" + (RETRY_DELAY_MS / 1000) + " 秒后自动重试…");
            cancelRetry();
            retryTask = new RetryLoad(this);
            ui.postDelayed(retryTask, RETRY_DELAY_MS);
        } else {
            showError(msg + "\n请确认手机网络后点「重试」");
        }
    }

    private void showError(String msg) {
        if (errShown && msg.contentEquals(errText.getText())) return;
        errShown = true;
        errText.setText(msg);
        errPanel.setVisibility(LinearLayout.VISIBLE);
        errPanel.bringToFront();
    }

    private void hideError() {
        errShown = false;
        errPanel.setVisibility(LinearLayout.GONE);
    }

    /* 消息令牌已不需要（watchdog/retryTask 字段直持） */

    /** 加载完成回调：校验页面标记，判定"假成功"
     *  注意：必须实现**原始类型** ValueCallback（非 ValueCallback&lt;String&gt;）——
     *  d8 8.2.2 对带泛型签名的嵌套类（编译器桥方法/Signature）同样必崩 NPE。 */
    @SuppressWarnings({"rawtypes", "unchecked"})
    private static class PageCheck implements ValueCallback {
        private final MainActivity a;

        PageCheck(MainActivity a) { this.a = a; }

        @Override
        public void onReceiveValue(Object value) {
            if ("true".equals(value)) {
                a.pageOk = true;
                a.cancelWatchdog();
                a.hideError();
            } else if (!a.loadHadError) {
                a.onMainError("页面脚本未就绪（WebView 兼容或资源加载不完整）");
            }
        }
    }

    private static class Watchdog implements Runnable {
        private final MainActivity a;

        Watchdog(MainActivity a) { this.a = a; }

        @Override
        public void run() { a.onWatchdog(); }
    }

    private static class RetryLoad implements Runnable {
        private final MainActivity a;

        RetryLoad(MainActivity a) { this.a = a; }

        @Override
        public void run() { a.retryNow(); }
    }

    private static class ShellClient extends WebViewClient {
        private final MainActivity a;

        ShellClient(MainActivity a) { this.a = a; }

        @Override
        public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
            /* 只处理主框架：子资源（favicon 等）失败不进错误面板 */
            if (request != null && request.isForMainFrame()) {
                a.onMainError("页面加载失败：" + error.getDescription() + "（" + error.getErrorCode() + "）");
            }
        }

        @Override
        public void onReceivedHttpError(WebView view, WebResourceRequest request, WebResourceResponse response) {
            if (request != null && request.isForMainFrame()) {
                a.onMainError("服务器返回 HTTP " + response.getStatusCode());
            }
        }

        @Override
        public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
            /* 返回 true=自己处理（不杀 App）：重建 WebView 并重新加载 */
            a.rebuildAfterRenderGone(view);
            return true;
        }

        @Override
        public void onPageFinished(WebView view, String url) {
            if (a.loadHadError) return;
            /* 加载"成功"不等于页面可用：校验页面自己的标记（body.rc-app）。
             * 不通过=拿到非本页内容/脚本未执行（旧缓存页、代理页、半包）。 */
            view.evaluateJavascript(
                    "(function(){try{return !!(document.body&&document.body.className&&document.body.className.indexOf('rc-app')>=0)}catch(e){return false}})()",
                    new PageCheck(a));
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        /* 兜底：WebView 被系统回收后 getUrl() 为空 → 强制重新加载 */
        if (web != null && web.getUrl() == null) loadHome();
    }

    @Override
    protected void onDestroy() {
        cancelWatchdog();
        if (web != null) {
            web.destroy();
            web = null;
        }
        super.onDestroy();
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        /* 返回键：页面可回退则回退，否则交系统（退出） */
        if (keyCode == KeyEvent.KEYCODE_BACK && web != null && web.canGoBack()) {
            web.goBack();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }
}
