package org.shiguang.share;

import android.app.*;
import android.content.*;
import android.database.Cursor;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.net.*;
import android.net.wifi.WifiManager;
import android.os.*;
import android.provider.OpenableColumns;
import android.text.*;
import android.text.method.PasswordTransformationMethod;
import android.util.TypedValue;
import android.view.*;
import android.webkit.MimeTypeMap;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.*;
import java.util.concurrent.atomic.AtomicBoolean;

public final class InboxActivity extends Activity {
    static { System.loadLibrary("sharing"); }

    private static native boolean openNative(String root);
    private static native String state();
    private static native String control(String requestJson);
    private static native void suspendNetwork();
    private static native void resumeNetwork();
    private static native void closePanel();
    private static native boolean enabled();
    private static native void networks(String cidrs);
    private static native String capture();
    private static native String choose(String frozen, String selectedIds);
    private static native String submit(String snapshot, byte[] utf8Name, int ownedFd);

    private static final AtomicBoolean reading = new AtomicBoolean();
    private static final AtomicBoolean exporting = new AtomicBoolean();
    private static final int SAVE_DOCUMENT = 41;
    private static final int PICK_FILE = 42;

    private String picker, ceiling, pendingId;
    private Uri incoming;
    private boolean resumed;
    private boolean showingDevices;

    private ConnectivityManager cm;
    private WifiManager.MulticastLock lock;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private TransferModel.State latestState;
    private String lastFeedSig = "";
    private String lastPeersSig = "";
    private String lastFoundSig = "";
    private String transientBanner = "";

    // Main Transfer screen views
    private LinearLayout rootFrame;
    private LinearLayout transferScreen;
    private View statusDot;
    private TextView statusFactView;
    private Button quickPowerBtn;
    private LinearLayout bannerBox;
    private TextView bannerText;
    private LinearLayout feedContainer;
    private Button sendPrimaryBtn;

    // Destinations bottom sheet state
    private Dialog destDialog;
    private String activeDestFileId;
    private TextView destFileTitle;
    private LinearLayout destRowsContainer;

    // Secondary Devices screen views
    private LinearLayout devicesScreen;
    private TextView devicesStateLabel;
    private Button devicesPowerBtn;
    private TextView devicesErrorView;
    private TextView localPinView;
    private TextView localAddrView;
    private LinearLayout peersContainer;
    private LinearLayout pairSection;
    private LinearLayout foundContainer;
    private Spinner modeSpinner;
    private EditText addrInput;
    private EditText pinInput;
    private TextView verifyPinPreview;
    private CheckBox verifyPinCheck;
    private EditText keyInput;
    private LinearLayout relayToolsBox;
    private EditText permitOutput;
    private String confirmedPeerSig = "";
    private long permitVersion;
    private long stateVersion;
    private final java.util.concurrent.ThreadPoolExecutor previews =
        new java.util.concurrent.ThreadPoolExecutor(0, 1, 5, java.util.concurrent.TimeUnit.SECONDS,
            new java.util.concurrent.LinkedBlockingQueue<Runnable>());
    private final android.util.LruCache<String, Bitmap> previewCache =
        new android.util.LruCache<String, Bitmap>(2 * 1024 * 1024) {
            protected int sizeOf(String id, Bitmap bitmap) { return bitmap.getAllocationByteCount(); }
        };
    private boolean keyVisible = false;

    private final ConnectivityManager.NetworkCallback changes = new ConnectivityManager.NetworkCallback() {
        @Override public void onLinkPropertiesChanged(Network n, LinkProperties lp) { refreshLinks(); }
        @Override public void onLost(Network n) { refreshLinks(); }
    };

    private final Runnable pollTask = new Runnable() {
        @Override public void run() {
            syncMulticastLock();
            refreshStateAsync();
            handler.postDelayed(this, 1500);
        }
    };

    private void syncMulticastLock() {
        if (lock != null && enabled() != lock.isHeld()) {
            if (lock.isHeld()) lock.release(); else lock.acquire();
        }
    }

    private void refreshLinks() {
        Network n = cm.getActiveNetwork();
        NetworkCapabilities caps = cm.getNetworkCapabilities(n);
        StringBuilder cidrs = new StringBuilder();
        if (caps != null && (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)
                || caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))) {
            LinkProperties lp = cm.getLinkProperties(n);
            if (lp != null) {
                try {
                    String name = lp.getInterfaceName();
                    java.net.NetworkInterface iface = name == null ? null : java.net.NetworkInterface.getByName(name);
                    if (iface != null) cidrs.append(iface.getName()).append('#').append(iface.getIndex()).append('|');
                } catch (java.net.SocketException ignored) {}
                for (LinkAddress a : lp.getLinkAddresses()) {
                    cidrs.append(a.getAddress().getHostAddress().split("%", 2)[0])
                        .append('/').append(a.getPrefixLength()).append(' ');
                }
            }
        }
        networks(cidrs.toString());
    }

    @Override
    public void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (!reading.get()) new File(getCacheDir(), "mobile-import.part").delete();
        if (saved != null) {
            pendingId = saved.getString("saving");
            picker = saved.getString("picker");
            ceiling = saved.getString("ceiling");
            incoming = saved.getParcelable("incoming");
            showingDevices = saved.getBoolean("devices", false);
        }

        if (!openNative(new File(getFilesDir(), "sharing").getAbsolutePath())) {
            TextView err = new TextView(this);
            err.setText("无法打开本机共享存储");
            err.setGravity(Gravity.CENTER);
            err.setTextColor(TransferDrawables.INK);
            err.setBackgroundColor(TransferDrawables.BG_PAGE);
            setContentView(err);
            return;
        }

        cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
        WifiManager manager = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
        if (manager != null) {
            lock = manager.createMulticastLock("拾光前台发现");
            lock.setReferenceCounted(false);
        }

        getWindow().setStatusBarColor(TransferDrawables.BG_PAGE);
        if (Build.VERSION.SDK_INT >= 23) {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
        }

        buildUI();
        setScreen(showingDevices);

        if (saved == null && (getIntent().getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) == 0) {
            acceptShare(getIntent());
        }
    }

    private int dp(float v) { return TransferDrawables.dp(this, v); }

    private void buildUI() {
        rootFrame = new LinearLayout(this);
        rootFrame.setOrientation(LinearLayout.VERTICAL);
        rootFrame.setBackgroundColor(TransferDrawables.BG_PAGE);
        rootFrame.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });

        transferScreen = buildTransferScreen();
        devicesScreen = buildDevicesScreen();
        rootFrame.addView(transferScreen, new LinearLayout.LayoutParams(-1, -1));
        rootFrame.addView(devicesScreen, new LinearLayout.LayoutParams(-1, -1));
        setContentView(rootFrame);
    }

    private LinearLayout buildTransferScreen() {
        LinearLayout screen = new LinearLayout(this);
        screen.setOrientation(LinearLayout.VERTICAL);
        screen.setBackgroundColor(TransferDrawables.BG_PAGE);

        // Top bar: brand badge + "拾光" on left, "我的设备" icon button on right
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        topBar.setPadding(dp(20), dp(14), dp(16), dp(8));

        ImageView brandIcon = new ImageView(this);
        brandIcon.setImageDrawable(TransferDrawables.brandBadge(this));
        LinearLayout.LayoutParams brandLp = new LinearLayout.LayoutParams(dp(26), dp(26));
        brandLp.rightMargin = dp(10);
        topBar.addView(brandIcon, brandLp);

        TextView brandTitle = new TextView(this);
        brandTitle.setText("拾光");
        brandTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        brandTitle.setTypeface(Typeface.DEFAULT_BOLD);
        brandTitle.setTextColor(TransferDrawables.INK);
        topBar.addView(brandTitle, new LinearLayout.LayoutParams(0, -2, 1));

        ImageButton devicesBtn = new ImageButton(this);
        devicesBtn.setImageDrawable(TransferDrawables.devicesIcon(this, TransferDrawables.INK_SUB));
        devicesBtn.setBackground(TransferDrawables.roundRect(Color.TRANSPARENT, dp(10)));
        devicesBtn.setContentDescription("我的设备");
        devicesBtn.setPadding(dp(10), dp(10), dp(10), dp(10));
        devicesBtn.setOnClickListener(v -> setScreen(true));
        topBar.addView(devicesBtn, new LinearLayout.LayoutParams(dp(44), dp(44)));
        screen.addView(topBar, new LinearLayout.LayoutParams(-1, -2));

        // Scrollable single-column transfer content
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(20), dp(8), dp(20), dp(16));

        TextView heading = new TextView(this);
        heading.setText("传输");
        heading.setTextSize(TypedValue.COMPLEX_UNIT_SP, 32);
        heading.setTypeface(Typeface.DEFAULT_BOLD);
        heading.setTextColor(TransferDrawables.INK);
        content.addView(heading);

        // Status fact row
        LinearLayout statusRow = new LinearLayout(this);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams srLp = new LinearLayout.LayoutParams(-1, -2);
        srLp.topMargin = dp(10);
        srLp.bottomMargin = dp(14);

        statusDot = new View(this);
        statusDot.setBackground(TransferDrawables.dot(TransferDrawables.DOT_OFF, dp(8)));
        LinearLayout.LayoutParams dotLp = new LinearLayout.LayoutParams(dp(8), dp(8));
        dotLp.rightMargin = dp(8);
        statusRow.addView(statusDot, dotLp);

        statusFactView = new TextView(this);
        statusFactView.setText("正在读取共享状态");
        statusFactView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        statusFactView.setTextColor(TransferDrawables.INK_SUB);
        statusRow.addView(statusFactView, new LinearLayout.LayoutParams(0, -2, 1));

        quickPowerBtn = makeGhostButton("开启共享", TransferDrawables.ACCENT);
        quickPowerBtn.setVisibility(View.GONE);
        quickPowerBtn.setOnClickListener(v -> {
            boolean pending = latestState != null && latestState.stopPending;
            sendControlAsync(TransferModel.simpleActionJson(pending ? "off" : "on"), null);
        });
        statusRow.addView(quickPowerBtn);
        content.addView(statusRow, srLp);

        // Optional factual notice/warning banner
        bannerBox = new LinearLayout(this);
        bannerBox.setOrientation(LinearLayout.VERTICAL);
        bannerBox.setBackground(TransferDrawables.roundRectStroke(
            TransferDrawables.BG_SOFT, TransferDrawables.DIVIDER, dp(1), dp(10)));
        bannerBox.setPadding(dp(12), dp(10), dp(12), dp(10));
        bannerBox.setVisibility(View.GONE);
        bannerText = new TextView(this);
        bannerText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        bannerText.setTextColor(TransferDrawables.INK_SUB);
        bannerBox.addView(bannerText);
        LinearLayout.LayoutParams bannerLp = new LinearLayout.LayoutParams(-1, -2);
        bannerLp.bottomMargin = dp(12);
        content.addView(bannerBox, bannerLp);

        // Recent transfers list (one row per file)
        feedContainer = new LinearLayout(this);
        feedContainer.setOrientation(LinearLayout.VERTICAL);
        content.addView(feedContainer, new LinearLayout.LayoutParams(-1, -2));

        scroll.addView(content, new ScrollView.LayoutParams(-1, -2));
        screen.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));

        // Bottom fixed primary action: "发送文件"
        LinearLayout bottomBar = new LinearLayout(this);
        bottomBar.setOrientation(LinearLayout.VERTICAL);
        bottomBar.setBackgroundColor(TransferDrawables.BG_PAGE);
        bottomBar.setPadding(dp(20), dp(10), dp(20), dp(18));

        sendPrimaryBtn = new Button(this);
        sendPrimaryBtn.setAllCaps(false);
        sendPrimaryBtn.setText("发送文件");
        sendPrimaryBtn.setTextColor(Color.WHITE);
        sendPrimaryBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        sendPrimaryBtn.setTypeface(Typeface.DEFAULT_BOLD);
        sendPrimaryBtn.setBackground(TransferDrawables.roundRect(TransferDrawables.ACCENT, dp(12)));
        sendPrimaryBtn.setStateListAnimator(null);
        sendPrimaryBtn.setOnClickListener(v -> showSendSheet());
        bottomBar.addView(sendPrimaryBtn, new LinearLayout.LayoutParams(-1, dp(48)));
        screen.addView(bottomBar, new LinearLayout.LayoutParams(-1, -2));

        return screen;
    }

    private LinearLayout buildDevicesScreen() {
        LinearLayout screen = new LinearLayout(this);
        screen.setOrientation(LinearLayout.VERTICAL);
        screen.setBackgroundColor(TransferDrawables.BG_PAGE);

        // Top nav bar
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        topBar.setPadding(dp(12), dp(12), dp(16), dp(8));

        Button backBtn = makeGhostButton("‹ 传输", TransferDrawables.ACCENT);
        backBtn.setOnClickListener(v -> setScreen(false));
        topBar.addView(backBtn);

        TextView title = new TextView(this);
        title.setText("我的设备");
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextColor(TransferDrawables.INK);
        title.setGravity(Gravity.CENTER);
        topBar.addView(title, new LinearLayout.LayoutParams(0, -2, 1));

        View spacer = new View(this);
        topBar.addView(spacer, new LinearLayout.LayoutParams(dp(56), dp(1)));
        screen.addView(topBar, new LinearLayout.LayoutParams(-1, -2));
        screen.addView(makeDivider());

        ScrollView scroll = new ScrollView(this);
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(18), dp(14), dp(18), dp(24));

        // 1. Power & status card
        LinearLayout powerCard = makeCard();
        LinearLayout powerRow = new LinearLayout(this);
        powerRow.setOrientation(LinearLayout.HORIZONTAL);
        powerRow.setGravity(Gravity.CENTER_VERTICAL);

        devicesStateLabel = new TextView(this);
        devicesStateLabel.setText("共享未开启");
        devicesStateLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        devicesStateLabel.setTypeface(Typeface.DEFAULT_BOLD);
        devicesStateLabel.setTextColor(TransferDrawables.INK);
        powerRow.addView(devicesStateLabel, new LinearLayout.LayoutParams(0, -2, 1));

        devicesPowerBtn = new Button(this);
        devicesPowerBtn.setAllCaps(false);
        devicesPowerBtn.setText("开启共享");
        devicesPowerBtn.setTextColor(Color.WHITE);
        devicesPowerBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        devicesPowerBtn.setBackground(TransferDrawables.roundRect(TransferDrawables.ACCENT, dp(10)));
        devicesPowerBtn.setPadding(dp(16), dp(8), dp(16), dp(8));
        devicesPowerBtn.setStateListAnimator(null);
        devicesPowerBtn.setOnClickListener(v -> onToggleSharing());
        powerRow.addView(devicesPowerBtn);
        powerCard.addView(powerRow);

        devicesErrorView = new TextView(this);
        devicesErrorView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        devicesErrorView.setTextColor(TransferDrawables.DANGER);
        devicesErrorView.setVisibility(View.GONE);
        LinearLayout.LayoutParams errLp = new LinearLayout.LayoutParams(-1, -2);
        errLp.topMargin = dp(8);
        powerCard.addView(devicesErrorView, errLp);

        content.addView(powerCard, cardMargin());

        // 2. Local identity card
        LinearLayout localCard = makeCard();
        localCard.addView(makeSectionTitle("本机设备指纹"));
        localPinView = new TextView(this);
        localPinView.setTypeface(Typeface.MONOSPACE);
        localPinView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        localPinView.setTextColor(TransferDrawables.INK);
        localPinView.setTextIsSelectable(true);
        LinearLayout.LayoutParams lpPin = new LinearLayout.LayoutParams(-1, -2);
        lpPin.topMargin = dp(6);
        localCard.addView(localPinView, lpPin);

        Button copyPinBtn = makeSubtleButton("复制本机指纹");
        copyPinBtn.setOnClickListener(v -> {
            if (latestState != null && !latestState.pin.isEmpty()) {
                copyText("拾光设备指纹", latestState.pin, "已复制本机 64 位指纹");
            }
        });
        LinearLayout.LayoutParams cpLp = new LinearLayout.LayoutParams(-2, dp(36));
        cpLp.topMargin = dp(8);
        localCard.addView(copyPinBtn, cpLp);

        localAddrView = new TextView(this);
        localAddrView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        localAddrView.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams laLp = new LinearLayout.LayoutParams(-1, -2);
        laLp.topMargin = dp(8);
        localCard.addView(localAddrView, laLp);
        content.addView(localCard, cardMargin());

        // 3. Approved devices card
        LinearLayout peersCard = makeCard();
        peersCard.addView(makeSectionTitle("已批准设备"));
        peersContainer = new LinearLayout(this);
        peersContainer.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams pcLp = new LinearLayout.LayoutParams(-1, -2);
        pcLp.topMargin = dp(8);
        peersCard.addView(peersContainer, pcLp);
        content.addView(peersCard, cardMargin());

        // 4. Pairing & LAN Discovery card (visible only when sharing is ON)
        pairSection = makeCard();
        pairSection.setVisibility(View.GONE);
        pairSection.addView(makeSectionTitle("添加或更新设备"));

        TextView foundLabel = new TextView(this);
        foundLabel.setText("附近局域网设备（点选填入地址与指纹）");
        foundLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        foundLabel.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams flLp = new LinearLayout.LayoutParams(-1, -2);
        flLp.topMargin = dp(8);
        pairSection.addView(foundLabel, flLp);

        foundContainer = new LinearLayout(this);
        foundContainer.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams fcLp = new LinearLayout.LayoutParams(-1, -2);
        fcLp.topMargin = dp(6);
        pairSection.addView(foundContainer, fcLp);

        // Mode spinner
        pairSection.addView(makeFieldLabel("连接方式"));
        modeSpinner = new Spinner(this);
        ArrayAdapter<String> modeAdapter = new ArrayAdapter<>(this,
            android.R.layout.simple_spinner_dropdown_item,
            new String[]{"同一局域网", "公网直连", "自建中继"});
        modeSpinner.setAdapter(modeAdapter);
        modeSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                maskKey();
                permitVersion++;
                relayToolsBox.setVisibility(pos == 2 ? View.VISIBLE : View.GONE);
                permitOutput.setText("");
                resetFingerprintConfirm();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        pairSection.addView(modeSpinner, new LinearLayout.LayoutParams(-1, -2));

        // Address
        pairSection.addView(makeFieldLabel("对端或中继地址（IP:端口，公网被连方可留空）"));
        addrInput = makeEditText("例如 192.168.1.20:43751", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        pairSection.addView(addrInput, new LinearLayout.LayoutParams(-1, -2));

        // Peer 64-hex Pin
        pairSection.addView(makeFieldLabel("对方 64 位设备指纹"));
        pinInput = makeEditText("64 位小写十六进制指纹", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        pinInput.setTypeface(Typeface.MONOSPACE);
        pairSection.addView(pinInput, new LinearLayout.LayoutParams(-1, -2));

        verifyPinPreview = new TextView(this);
        verifyPinPreview.setTypeface(Typeface.MONOSPACE);
        verifyPinPreview.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        verifyPinPreview.setTextColor(TransferDrawables.INK_SUB);
        verifyPinPreview.setBackground(TransferDrawables.roundRect(TransferDrawables.BG_SOFT, dp(8)));
        verifyPinPreview.setPadding(dp(10), dp(8), dp(10), dp(8));
        verifyPinPreview.setText("请填写完整的 64 位小写十六进制指纹");
        LinearLayout.LayoutParams vpLp = new LinearLayout.LayoutParams(-1, -2);
        vpLp.topMargin = dp(6);
        pairSection.addView(verifyPinPreview, vpLp);

        verifyPinCheck = new CheckBox(this);
        verifyPinCheck.setText("我已在对方设备上核对完整 64 位指纹");
        verifyPinCheck.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        verifyPinCheck.setTextColor(TransferDrawables.INK);
        verifyPinCheck.setOnCheckedChangeListener((btn, checked) -> {
            if (!checked) {
                confirmedPeerSig = "";
                return;
            }
            String pin = pinInput.getText().toString().trim();
            if (!TransferModel.isHex64(pin) || !TransferModel.pinGroups(pin).equals(verifyPinPreview.getText().toString())) {
                resetFingerprintConfirm();
                setDevicesError("请先填写并核对完整的 64 位小写指纹");
                return;
            }
            confirmedPeerSig = currentPeerSignature();
            setDevicesError("");
        });
        pairSection.addView(verifyPinCheck, new LinearLayout.LayoutParams(-1, -2));

        // Shared key
        pairSection.addView(makeFieldLabel("共享密钥（局域网可选，公网/中继必填 64 位小写十六进制）"));
        keyInput = makeEditText("留空或填入 64 位共享密钥", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        maskKey();
        keyInput.setSaveEnabled(false);
        keyInput.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        keyInput.setTypeface(Typeface.MONOSPACE);
        pairSection.addView(keyInput, new LinearLayout.LayoutParams(-1, -2));

        LinearLayout keyBtnRow = new LinearLayout(this);
        keyBtnRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams kbrLp = new LinearLayout.LayoutParams(-1, -2);
        kbrLp.topMargin = dp(6);
        Button genKeyBtn = makeSubtleButton("生成 256 位密钥");
        genKeyBtn.setOnClickListener(v -> generateSharedKey());
        Button toggleKeyBtn = makeSubtleButton("显示/隐藏");
        toggleKeyBtn.setOnClickListener(v -> {
            keyVisible = !keyVisible;
            keyInput.setTransformationMethod(keyVisible ? null : PasswordTransformationMethod.getInstance());
            keyInput.setSelection(keyInput.getText().length());
        });
        LinearLayout.LayoutParams b1 = new LinearLayout.LayoutParams(0, dp(36), 1);
        b1.rightMargin = dp(8);
        keyBtnRow.addView(genKeyBtn, b1);
        keyBtnRow.addView(toggleKeyBtn, new LinearLayout.LayoutParams(0, dp(36), 1));
        pairSection.addView(keyBtnRow, kbrLp);

        // Relay permit derivation
        relayToolsBox = new LinearLayout(this);
        relayToolsBox.setOrientation(LinearLayout.VERTICAL);
        relayToolsBox.setVisibility(View.GONE);
        LinearLayout.LayoutParams rtLp = new LinearLayout.LayoutParams(-1, -2);
        rtLp.topMargin = dp(10);

        Button deriveBtn = makeSubtleButton("派生中继准入值");
        deriveBtn.setOnClickListener(v -> derivePermit());
        relayToolsBox.addView(deriveBtn, new LinearLayout.LayoutParams(-1, dp(38)));

        permitOutput = makeEditText("派生的中继准入值（交给自建中继，勿泄露共享密钥）", InputType.TYPE_CLASS_TEXT);
        permitOutput.setFocusable(false);
        permitOutput.setKeyListener(null);
        permitOutput.setTypeface(Typeface.MONOSPACE);
        permitOutput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        LinearLayout.LayoutParams poLp = new LinearLayout.LayoutParams(-1, -2);
        poLp.topMargin = dp(6);
        relayToolsBox.addView(permitOutput, poLp);

        Button copyPermitBtn = makeSubtleButton("复制准入值");
        copyPermitBtn.setOnClickListener(v -> {
            String p = permitOutput.getText().toString().trim();
            if (!p.isEmpty()) copyText("拾光中继准入值", p, "已复制中继准入值");
        });
        LinearLayout.LayoutParams cp2 = new LinearLayout.LayoutParams(-2, dp(34));
        cp2.topMargin = dp(4);
        relayToolsBox.addView(copyPermitBtn, cp2);
        pairSection.addView(relayToolsBox, rtLp);

        // Reset fingerprint confirmation whenever any pairing input changes
        TextWatcher resetWatcher = new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int st, int c, int a) {}
            @Override public void onTextChanged(CharSequence s, int st, int b, int c) {}
            @Override public void afterTextChanged(Editable s) {
                resetFingerprintConfirm();
                if (s == keyInput.getText()) { permitVersion++; permitOutput.setText(""); }
            }
        };
        addrInput.addTextChangedListener(resetWatcher);
        pinInput.addTextChangedListener(resetWatcher);
        keyInput.addTextChangedListener(resetWatcher);

        Button approveBtn = new Button(this);
        approveBtn.setAllCaps(false);
        approveBtn.setText("批准此设备");
        approveBtn.setTextColor(Color.WHITE);
        approveBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        approveBtn.setTypeface(Typeface.DEFAULT_BOLD);
        approveBtn.setBackground(TransferDrawables.roundRect(TransferDrawables.ACCENT, dp(10)));
        approveBtn.setStateListAnimator(null);
        approveBtn.setOnClickListener(v -> submitApprove());
        LinearLayout.LayoutParams apLp = new LinearLayout.LayoutParams(-1, dp(44));
        apLp.topMargin = dp(14);
        pairSection.addView(approveBtn, apLp);

        content.addView(pairSection, cardMargin());

        scroll.addView(content, new ScrollView.LayoutParams(-1, -2));
        screen.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        return screen;
    }

    private void setScreen(boolean devices) {
        if (!devices && keyInput != null) clearSensitivePairFields();
        showingDevices = devices;
        if (transferScreen != null) transferScreen.setVisibility(devices ? View.GONE : View.VISIBLE);
        if (devicesScreen != null) devicesScreen.setVisibility(devices ? View.VISIBLE : View.GONE);
        refreshStateAsync();
    }

    @Override
    public void onBackPressed() {
        if (showingDevices) {
            setScreen(false);
            return;
        }
        super.onBackPressed();
    }

    private void refreshStateAsync() {
        final long version = ++stateVersion;
        new Thread(() -> {
            String raw = state();
            if (raw == null) return;
            TransferModel.State parsed = TransferModel.parseState(raw);
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (version == stateVersion) applyState(parsed);
            });
        }, "拾光状态读取").start();
    }

    private void applyState(TransferModel.State s) {
        latestState = s;

        // 1. Main Transfer header status fact
        int dotColor = s.stopPending ? TransferDrawables.WARN
            : (s.on ? TransferDrawables.GREEN : TransferDrawables.DOT_OFF);
        statusDot.setBackground(TransferDrawables.dot(dotColor, dp(8)));
        statusFactView.setText(TransferModel.connectionFact(s));
        if (s.stopPending) {
            quickPowerBtn.setText("重试保存关闭");
            quickPowerBtn.setTextColor(TransferDrawables.WARN);
            quickPowerBtn.setVisibility(View.VISIBLE);
        } else if (!s.on) {
            quickPowerBtn.setText("开启共享");
            quickPowerBtn.setTextColor(TransferDrawables.ACCENT);
            quickPowerBtn.setVisibility(View.VISIBLE);
        } else {
            quickPowerBtn.setVisibility(View.GONE);
        }

        // Banner for real warnings / notices / transient operation feedback
        StringBuilder b = new StringBuilder();
        if (!s.warning.isEmpty()) b.append(s.warning);
        if (!s.notice.isEmpty()) {
            if (b.length() > 0) b.append('\n');
            b.append(s.notice);
        }
        if (!transientBanner.isEmpty()) {
            if (b.length() > 0) b.append('\n');
            b.append(transientBanner);
        }
        if (b.length() > 0) {
            bannerText.setText(b.toString());
            bannerBox.setVisibility(View.VISIBLE);
        } else {
            bannerBox.setVisibility(View.GONE);
        }

        // 2. Main Transfer feed (single row per file, grouped by real date when available)
        List<TransferModel.FeedEntry> feed = TransferModel.buildFeed(s);
        String feedSig = computeFeedSignature(s, feed);
        if (!feedSig.equals(lastFeedSig)) {
            lastFeedSig = feedSig;
            renderFeed(s, feed);
        }

        // 3. Keep open destinations bottom sheet live-updated
        if (destDialog != null && destDialog.isShowing() && activeDestFileId != null) {
            TransferModel.OutgoingGroup liveGroup = null;
            for (TransferModel.OutgoingGroup g : TransferModel.groupOutgoing(s.outgoing, s.peers)) {
                if (activeDestFileId.equals(g.fileId)) {
                    liveGroup = g;
                    break;
                }
            }
            if (liveGroup == null) {
                destDialog.dismiss();
            } else {
                populateDestinationsSheet(liveGroup);
            }
        }

        // 4. Secondary "我的设备" screen
        devicesStateLabel.setText(s.stopPending ? "网络已停止 · 关闭尚未保存"
            : (s.on ? "共享已开启" : "共享未开启"));
        devicesPowerBtn.setText(s.stopPending ? "重试保存关闭" : (s.on ? "关闭共享" : "开启共享"));
        devicesPowerBtn.setBackground(TransferDrawables.roundRect(
            s.on ? TransferDrawables.BG_SOFT : TransferDrawables.ACCENT, dp(10)));
        devicesPowerBtn.setTextColor(s.on ? TransferDrawables.INK : Color.WHITE);

        localPinView.setText(s.pin.isEmpty() ? "正在初始化…" : TransferModel.pinGroups(s.pin));
        if (s.addresses.isEmpty()) {
            localAddrView.setText("当前无可用本机局域网地址");
        } else {
            StringBuilder sb = new StringBuilder("本机地址：");
            for (int i = 0; i < s.addresses.size(); i++) {
                if (i > 0) sb.append(" / ");
                sb.append(s.addresses.get(i));
            }
            localAddrView.setText(sb.toString());
        }

        pairSection.setVisibility(s.on ? View.VISIBLE : View.GONE);

        String peersSig = computePeersSignature(s.peers);
        if (!peersSig.equals(lastPeersSig)) {
            lastPeersSig = peersSig;
            renderPeers(s.peers);
        }

        String foundSig = computeFoundSignature(s.found);
        if (!foundSig.equals(lastFoundSig)) {
            lastFoundSig = foundSig;
            renderFound(s.found);
        }
    }

    private void renderFeed(TransferModel.State s, List<TransferModel.FeedEntry> feed) {
        previews.getQueue().clear();
        feedContainer.removeAllViews();
        if (feed.isEmpty()) {
            LinearLayout empty = new LinearLayout(this);
            empty.setOrientation(LinearLayout.VERTICAL);
            empty.setGravity(Gravity.CENTER_HORIZONTAL);
            empty.setBackground(TransferDrawables.roundRectStroke(
                TransferDrawables.BG_WHITE, TransferDrawables.DIVIDER, dp(1), dp(14)));
            empty.setPadding(dp(20), dp(28), dp(20), dp(28));

            TextView title = new TextView(this);
            title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            title.setTextColor(TransferDrawables.INK);
            title.setGravity(Gravity.CENTER);

            TextView desc = new TextView(this);
            desc.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            desc.setTextColor(TransferDrawables.INK_MUTED);
            desc.setGravity(Gravity.CENTER);
            LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(-1, -2);
            dLp.topMargin = dp(6);

            if (s.stopPending) {
                title.setText("关闭尚未保存");
                desc.setText("网络已停止。请恢复本机存储空间后点“重试保存关闭”。");
            } else if (!s.on) {
                title.setText("共享未开启");
                desc.setText("开启共享并配对设备后，可在此查看近期收发记录。");
            } else {
                title.setText("暂无近期传输");
                desc.setText(s.peers.isEmpty()
                    ? "请先点右上角进入“我的设备”完成双端配对。"
                    : "点下方“发送文件”或从其他应用分享到拾光。");
            }
            empty.addView(title);
            empty.addView(desc, dLp);

            if (!s.on && !s.stopPending) {
                Button goBtn = makeSubtleButton("打开我的设备");
                goBtn.setOnClickListener(v -> setScreen(true));
                LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(-2, dp(38));
                bLp.topMargin = dp(14);
                empty.addView(goBtn, bLp);
            }
            feedContainer.addView(empty, new LinearLayout.LayoutParams(-1, -2));
            return;
        }

        long now = System.currentTimeMillis();
        String currentGroup = null;
        for (int i = 0; i < feed.size(); i++) {
            TransferModel.FeedEntry entry = feed.get(i);
            String dateLabel = TransferModel.formatDateGroup(entry.created, now);
            if (!dateLabel.isEmpty() && !dateLabel.equals(currentGroup)) {
                currentGroup = dateLabel;
                feedContainer.addView(buildDateHeader(dateLabel));
            }
            feedContainer.addView(buildFeedRow(entry));
            if (i < feed.size() - 1) {
                feedContainer.addView(makeDivider());
            }
        }
    }

    private View buildDateHeader(String label) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.topMargin = dp(6);
        lp.bottomMargin = dp(8);
        row.setLayoutParams(lp);

        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        tv.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams tLp = new LinearLayout.LayoutParams(-2, -2);
        tLp.rightMargin = dp(10);
        row.addView(tv, tLp);

        View line = new View(this);
        line.setBackgroundColor(TransferDrawables.DIVIDER);
        row.addView(line, new LinearLayout.LayoutParams(0, dp(1), 1));
        return row;
    }

    private View buildFeedRow(final TransferModel.FeedEntry entry) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(14), 0, dp(14));
        row.setClickable(true);
        row.setFocusable(true);
        row.setOnClickListener(v -> {
            if (entry.isOutgoing) {
                showDestinationsSheet(entry.outgoing);
            } else {
                export(entry.inbox.id);
            }
        });

        ImageView icon = new ImageView(this);
        String category = TransferModel.fileCategory(entry.name);
        icon.setImageDrawable(TransferDrawables.categoryTile(this, category));
        if (!entry.isOutgoing && "image".equals(category)) {
            final String id = entry.inbox.id;
            icon.setScaleType(ImageView.ScaleType.CENTER_CROP);
            Bitmap cached = previewCache.get(id);
            if (cached != null) icon.setImageBitmap(cached);
            else previews.execute(() -> {
                File file = InboxProvider.receivedFile(getFilesDir(), id);
                Bitmap bitmap = thumbnail(file);
                if (bitmap != null) runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    previewCache.put(id, bitmap);
                    icon.setImageBitmap(bitmap);
                });
            });
        }
        LinearLayout.LayoutParams iconLp = new LinearLayout.LayoutParams(dp(44), dp(44));
        iconLp.rightMargin = dp(14);
        row.addView(icon, iconLp);

        LinearLayout textCol = new LinearLayout(this);
        textCol.setOrientation(LinearLayout.VERTICAL);

        TextView nameView = new TextView(this);
        nameView.setText(entry.name);
        nameView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        nameView.setTypeface(Typeface.DEFAULT_BOLD);
        nameView.setTextColor(TransferDrawables.INK);
        nameView.setMaxLines(1);
        nameView.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        textCol.addView(nameView);

        TextView subView = new TextView(this);
        subView.setText(entry.isOutgoing
            ? TransferModel.outgoingSubtitle(entry.outgoing)
            : TransferModel.inboxSubtitle(entry.inbox));
        subView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        subView.setTextColor(TransferDrawables.INK_SUB);
        subView.setMaxLines(2);
        LinearLayout.LayoutParams sLp = new LinearLayout.LayoutParams(-1, -2);
        sLp.topMargin = dp(4);
        textCol.addView(subView, sLp);

        if (entry.isOutgoing) {
            TransferModel.DeliveryRow active = TransferModel.activeProgressRow(entry.outgoing);
            if (active != null && active.total > 0) {
                textCol.addView(makeProgressTrack(TransferModel.progressPermille(active.sent, active.total)));
            }
        }

        row.addView(textCol, new LinearLayout.LayoutParams(0, -2, 1));

        TextView chevron = new TextView(this);
        chevron.setText("›");
        chevron.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        chevron.setTextColor(TransferDrawables.INK_MUTED);
        chevron.setPadding(dp(10), 0, dp(2), 0);
        row.addView(chevron);
        return row;
    }

    // Inspect dimensions before allocating; never decode a desktop source or a whole large bitmap.
    static Bitmap thumbnail(File file) {
        if (file == null || file.length() > 32L * 1024 * 1024) return null;
        try {
            BitmapFactory.Options opt = new BitmapFactory.Options();
            opt.inJustDecodeBounds = true;
            BitmapFactory.decodeFile(file.getPath(), opt);
            if (opt.outWidth < 1 || opt.outHeight < 1 || opt.outWidth > 32768 || opt.outHeight > 32768
                    || (long) opt.outWidth * opt.outHeight > 64000000) return null;
            opt.inSampleSize = 1;
            while (Math.max(opt.outWidth, opt.outHeight) > 192 * opt.inSampleSize) opt.inSampleSize *= 2;
            opt.inJustDecodeBounds = false;
            return BitmapFactory.decodeFile(file.getPath(), opt);
        } catch (RuntimeException e) { return null; }
    }

    private View makeProgressTrack(int permille) {
        FrameLayout track = new FrameLayout(this);
        track.setBackground(TransferDrawables.roundRect(TransferDrawables.TRACK, dp(2)));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, dp(4));
        lp.topMargin = dp(8);
        track.setLayoutParams(lp);

        int clamped = Math.max(0, Math.min(1000, permille));
        LinearLayout barRow = new LinearLayout(this);
        barRow.setOrientation(LinearLayout.HORIZONTAL);
        barRow.setWeightSum(1000f);
        View fill = new View(this);
        fill.setBackground(TransferDrawables.roundRect(TransferDrawables.ACCENT, dp(2)));
        barRow.addView(fill, new LinearLayout.LayoutParams(0, -1, clamped));
        View rest = new View(this);
        barRow.addView(rest, new LinearLayout.LayoutParams(0, -1, 1000 - clamped));
        track.addView(barRow, new FrameLayout.LayoutParams(-1, -1));
        return track;
    }

    private void showDestinationsSheet(TransferModel.OutgoingGroup group) {
        if (destDialog != null && destDialog.isShowing()) {
            destDialog.dismiss();
        }
        activeDestFileId = group.fileId;

        Dialog dialog = new Dialog(this, android.R.style.Theme_Translucent_NoTitleBar);
        Window w = dialog.getWindow();
        if (w != null) {
            w.setGravity(Gravity.BOTTOM);
            w.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            w.setDimAmount(0.28f);
        }

        LinearLayout sheet = new LinearLayout(this);
        sheet.setOrientation(LinearLayout.VERTICAL);
        sheet.setBackground(TransferDrawables.topRounded(TransferDrawables.BG_WHITE, dp(22)));
        sheet.setPadding(dp(22), dp(12), dp(22), dp(22));

        // Handle bar
        View handle = new View(this);
        handle.setBackground(TransferDrawables.roundRect(0xFFCAD4DB, dp(2)));
        LinearLayout.LayoutParams hLp = new LinearLayout.LayoutParams(dp(50), dp(4));
        hLp.gravity = Gravity.CENTER_HORIZONTAL;
        hLp.bottomMargin = dp(18);
        sheet.addView(handle, hLp);

        TextView title = new TextView(this);
        title.setText("发送去向");
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextColor(TransferDrawables.INK);
        sheet.addView(title);

        destFileTitle = new TextView(this);
        destFileTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        destFileTitle.setTextColor(TransferDrawables.INK_SUB);
        destFileTitle.setMaxLines(2);
        destFileTitle.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        LinearLayout.LayoutParams fLp = new LinearLayout.LayoutParams(-1, -2);
        fLp.topMargin = dp(4);
        fLp.bottomMargin = dp(14);
        sheet.addView(destFileTitle, fLp);

        sheet.addView(makeDivider());

        ScrollView rowsScroll = new ScrollView(this);
        destRowsContainer = new LinearLayout(this);
        destRowsContainer.setOrientation(LinearLayout.VERTICAL);
        rowsScroll.addView(destRowsContainer, new ScrollView.LayoutParams(-1, -2));
        LinearLayout.LayoutParams rsLp = new LinearLayout.LayoutParams(-1, -2);
        rsLp.topMargin = dp(4);
        sheet.addView(rowsScroll, rsLp);

        TextView note = new TextView(this);
        note.setText("停止发送不会撤回对方已收到的文件。");
        note.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        note.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams nLp = new LinearLayout.LayoutParams(-1, -2);
        nLp.topMargin = dp(14);
        sheet.addView(note, nLp);

        populateDestinationsSheet(group);

        dialog.setContentView(sheet);
        dialog.setCanceledOnTouchOutside(true);
        dialog.setOnDismissListener(d -> {
            destDialog = null;
            activeDestFileId = null;
        });
        destDialog = dialog;
        dialog.show();
    }

    private void populateDestinationsSheet(TransferModel.OutgoingGroup group) {
        if (destFileTitle == null || destRowsContainer == null) return;
        destFileTitle.setText(group.name);
        destRowsContainer.removeAllViews();

        for (int i = 0; i < group.rows.size(); i++) {
            final TransferModel.DeliveryRow row = group.rows.get(i);
            LinearLayout item = new LinearLayout(this);
            item.setOrientation(LinearLayout.HORIZONTAL);
            item.setGravity(Gravity.CENTER_VERTICAL);
            item.setPadding(0, dp(14), 0, dp(14));

            ImageView devIcon = new ImageView(this);
            devIcon.setImageDrawable(TransferDrawables.monitorIcon(this, TransferDrawables.INK_SUB));
            LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(dp(22), dp(22));
            dLp.rightMargin = dp(12);
            item.addView(devIcon, dLp);

            LinearLayout info = new LinearLayout(this);
            info.setOrientation(LinearLayout.VERTICAL);

            TextView devName = new TextView(this);
            devName.setText(row.device);
            devName.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
            devName.setTypeface(Typeface.DEFAULT_BOLD);
            devName.setTextColor(TransferDrawables.INK);
            info.addView(devName);

            TextView detail = new TextView(this);
            detail.setText(TransferModel.rowDetail(row));
            detail.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            detail.setTextColor("sending".equals(row.status) ? TransferDrawables.ACCENT
                : ("confirming".equals(row.status) || "unavailable".equals(row.status) ? TransferDrawables.WARN
                : ("error".equals(row.status) ? TransferDrawables.DANGER
                : ("received".equals(row.status) ? TransferDrawables.GREEN : TransferDrawables.INK_SUB))));
            LinearLayout.LayoutParams dtLp = new LinearLayout.LayoutParams(-1, -2);
            dtLp.topMargin = dp(3);
            info.addView(detail, dtLp);

            if (("sending".equals(row.status) || "confirming".equals(row.status)) && row.total > 0) {
                info.addView(makeProgressTrack(TransferModel.progressPermille(row.sent, row.total)));
            }

            item.addView(info, new LinearLayout.LayoutParams(0, -2, 1));

            if (row.cancelable) {
                Button stopBtn = makeGhostButton("停止", TransferDrawables.ACCENT);
                stopBtn.setOnClickListener(v -> confirmStopDestination(row));
                item.addView(stopBtn);
            }

            destRowsContainer.addView(item);
            if (i < group.rows.size() - 1) {
                destRowsContainer.addView(makeDivider());
            }
        }
    }

    private void confirmStopDestination(final TransferModel.DeliveryRow row) {
        new AlertDialog.Builder(this)
            .setTitle("停止发往此设备？")
            .setMessage("仅停止向「" + row.device + "」发送「" + row.name + "」，不影响其他文件或设备，也无法撤回对方已收到的文件。")
            .setNegativeButton("暂不停止", null)
            .setPositiveButton("确认停止", (d, w) -> sendControlAsync(
                TransferModel.cancelDeliveryJson(row.id, row.pin),
                reply -> {
                    if (!reply.ok) message(reply.error.isEmpty() ? "取消失败" : reply.error);
                    else message("已停止向该设备投递");
                }))
            .show();
    }

    private void showSendSheet() {
        Dialog dialog = new Dialog(this, android.R.style.Theme_Translucent_NoTitleBar);
        Window w = dialog.getWindow();
        if (w != null) {
            w.setGravity(Gravity.BOTTOM);
            w.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            w.addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            w.setDimAmount(0.28f);
        }

        LinearLayout sheet = new LinearLayout(this);
        sheet.setOrientation(LinearLayout.VERTICAL);
        sheet.setBackground(TransferDrawables.topRounded(TransferDrawables.BG_WHITE, dp(22)));
        sheet.setPadding(dp(22), dp(12), dp(22), dp(22));

        View handle = new View(this);
        handle.setBackground(TransferDrawables.roundRect(0xFFCAD4DB, dp(2)));
        LinearLayout.LayoutParams hLp = new LinearLayout.LayoutParams(dp(50), dp(4));
        hLp.gravity = Gravity.CENTER_HORIZONTAL;
        hLp.bottomMargin = dp(14);
        sheet.addView(handle, hLp);

        TextView title = new TextView(this);
        title.setText("发送文件");
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextColor(TransferDrawables.INK);
        sheet.addView(title);

        TextView hint = new TextView(this);
        hint.setText("只在主动选择时读取图片或文件，发送给选择时已完成首次同步的设备。");
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        hint.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams hintLp = new LinearLayout.LayoutParams(-1, -2);
        hintLp.topMargin = dp(4);
        hintLp.bottomMargin = dp(14);
        sheet.addView(hint, hintLp);

        sheet.addView(makeSheetAction("选择图片", "从系统相册选取一张图片", v -> { dialog.dismiss(); pick(true); }));
        sheet.addView(makeDivider());
        sheet.addView(makeSheetAction("选择文件", "从系统文件选择器选取一个文件", v -> { dialog.dismiss(); pick(false); }));
        sheet.addView(makeDivider());
        sheet.addView(makeSheetAction("粘贴发送", "仅读取剪贴板中的图片或获准文件，不读文本", v -> { dialog.dismiss(); paste(); }));

        dialog.setContentView(sheet);
        dialog.setCanceledOnTouchOutside(true);
        dialog.show();
    }

    private View makeSheetAction(String title, String subtitle, View.OnClickListener click) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(0, dp(14), 0, dp(14));
        box.setClickable(true);
        box.setFocusable(true);
        box.setOnClickListener(click);

        TextView t = new TextView(this);
        t.setText(title);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setTextColor(TransferDrawables.INK);
        box.addView(t);

        TextView s = new TextView(this);
        s.setText(subtitle);
        s.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        s.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams sLp = new LinearLayout.LayoutParams(-1, -2);
        sLp.topMargin = dp(2);
        box.addView(s, sLp);
        return box;
    }

    private void renderPeers(List<TransferModel.PeerInfo> peers) {
        peersContainer.removeAllViews();
        if (peers.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("尚未批准任何设备，不会发送文件。");
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            empty.setTextColor(TransferDrawables.INK_MUTED);
            peersContainer.addView(empty);
            return;
        }
        for (int i = 0; i < peers.size(); i++) {
            final TransferModel.PeerInfo p = peers.get(i);
            LinearLayout card = new LinearLayout(this);
            card.setOrientation(LinearLayout.VERTICAL);
            card.setBackground(TransferDrawables.roundRectStroke(
                TransferDrawables.BG_SOFT, TransferDrawables.DIVIDER, dp(1), dp(10)));
            card.setPadding(dp(12), dp(10), dp(12), dp(10));

            LinearLayout head = new LinearLayout(this);
            head.setOrientation(LinearLayout.HORIZONTAL);
            head.setGravity(Gravity.CENTER_VERTICAL);

            TextView meta = new TextView(this);
            meta.setText(TransferModel.modeLabel(p.mode) + " · "
                + (p.address.isEmpty() ? "等待对端连入" : p.address) + " · "
                + (p.keyed ? "有密钥" : "仅指纹"));
            meta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            meta.setTypeface(Typeface.DEFAULT_BOLD);
            meta.setTextColor(TransferDrawables.INK);
            head.addView(meta, new LinearLayout.LayoutParams(0, -2, 1));

            Button revokeBtn = makeGhostButton("撤销", TransferDrawables.DANGER);
            revokeBtn.setOnClickListener(v -> confirmRevoke(p));
            head.addView(revokeBtn);
            card.addView(head);

            TextView pinTv = new TextView(this);
            pinTv.setText(p.pin);
            pinTv.setTypeface(Typeface.MONOSPACE);
            pinTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            pinTv.setTextColor(TransferDrawables.INK_MUTED);
            pinTv.setTextIsSelectable(true);
            LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(-1, -2);
            pLp.topMargin = dp(4);
            card.addView(pinTv, pLp);

            TextView stTv = new TextView(this);
            stTv.setText(p.status.isEmpty() ? "等待同步" : p.status.trim());
            stTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
            stTv.setTextColor(TransferDrawables.INK_SUB);
            LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(-1, -2);
            stLp.topMargin = dp(4);
            card.addView(stTv, stLp);

            LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(-1, -2);
            if (i > 0) cLp.topMargin = dp(8);
            peersContainer.addView(card, cLp);
        }
    }

    private void renderFound(List<TransferModel.FoundPeer> found) {
        foundContainer.removeAllViews();
        if (found.isEmpty()) {
            TextView none = new TextView(this);
            none.setText("暂未发现附近设备");
            none.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
            none.setTextColor(TransferDrawables.INK_MUTED);
            foundContainer.addView(none);
            return;
        }
        for (int i = 0; i < found.size(); i++) {
            final TransferModel.FoundPeer f = found.get(i);
            Button btn = makeSubtleButton(f.address + " · " + TransferModel.shortPin(f.pin));
            btn.setOnClickListener(v -> {
                modeSpinner.setSelection(0);
                addrInput.setText(f.address);
                pinInput.setText(f.pin);
                permitOutput.setText("");
                resetFingerprintConfirm();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, dp(38));
            if (i > 0) lp.topMargin = dp(6);
            foundContainer.addView(btn, lp);
        }
    }

    private void confirmRevoke(final TransferModel.PeerInfo peer) {
        new AlertDialog.Builder(this)
            .setTitle("撤销设备授权？")
            .setMessage("撤销后将断开与 " + (peer.address.isEmpty() ? TransferModel.shortPin(peer.pin) : peer.address)
                + " 的连接并阻止后续收发，已交付文件不会远程收回。")
            .setNegativeButton("取消", null)
            .setPositiveButton("确认撤销", (d, w) -> sendControlAsync(
                TransferModel.revokeJson(peer.pin),
                reply -> {
                    if (!reply.ok) setDevicesError(reply.error);
                    else { setDevicesError(""); message("已撤销设备授权"); }
                }))
            .show();
    }

    private void onToggleSharing() {
        boolean isOn = latestState != null && latestState.on;
        boolean pending = latestState != null && latestState.stopPending;
        if (isOn) {
            clearSensitivePairFields();
        }
        String action = (isOn || pending) ? "off" : "on";
        sendControlAsync(TransferModel.simpleActionJson(action), reply -> {
            if (!reply.ok) setDevicesError(reply.error);
            else setDevicesError("");
        });
    }

    private void generateSharedKey() {
        byte[] bytes = new byte[32];
        new SecureRandom().nextBytes(bytes);
        StringBuilder hex = new StringBuilder(64);
        for (byte b : bytes) hex.append(String.format(Locale.US, "%02x", b & 0xff));
        maskKey();
        keyInput.setText(hex.toString());
        permitOutput.setText("");
        resetFingerprintConfirm();
    }

    private void derivePermit() {
        String key = keyInput.getText().toString().trim();
        final long version = ++permitVersion;
        if (!"relay".equals(currentModeValue())) return;
        sendControlAsync(TransferModel.permitJson(key), reply -> {
            if (version != permitVersion || !"relay".equals(currentModeValue())
                    || !key.equals(keyInput.getText().toString().trim())) return;
            if (reply.ok) {
                permitOutput.setText(reply.permit);
                setDevicesError("");
            } else {
                permitOutput.setText("");
                setDevicesError(reply.error);
            }
        });
    }

    private void submitApprove() {
        String sig = currentPeerSignature();
        if (!verifyPinCheck.isChecked() || !sig.equals(confirmedPeerSig)) {
            resetFingerprintConfirm();
            setDevicesError("请先核对另一台设备显示的完整 64 位指纹并勾选确认");
            return;
        }
        String pin = pinInput.getText().toString().trim();
        String addr = addrInput.getText().toString().trim();
        String mode = currentModeValue();
        String key = keyInput.getText().toString().trim();
        sendControlAsync(TransferModel.approveJson(pin, addr, mode, key), reply -> {
            if (reply.ok) {
                clearSensitivePairFields();
                setDevicesError("");
                message("已批准设备，待双方同步后即可收发");
            } else {
                setDevicesError(reply.error);
            }
        });
    }

    private void clearSensitivePairFields() {
        maskKey();
        keyInput.setText("");
        permitVersion++;
        permitOutput.setText("");
        resetFingerprintConfirm();
    }

    private void maskKey() {
        keyVisible = false;
        keyInput.setTransformationMethod(PasswordTransformationMethod.getInstance());
    }

    private String currentModeValue() {
        int pos = modeSpinner != null ? modeSpinner.getSelectedItemPosition() : 0;
        if (pos == 1) return "direct";
        if (pos == 2) return "relay";
        return "lan";
    }

    private String currentPeerSignature() {
        return pinInput.getText().toString().trim() + "\0"
            + addrInput.getText().toString().trim() + "\0"
            + currentModeValue() + "\0"
            + keyInput.getText().toString().trim();
    }

    private void resetFingerprintConfirm() {
        confirmedPeerSig = "";
        if (verifyPinCheck != null && verifyPinCheck.isChecked()) {
            verifyPinCheck.setChecked(false);
        }
        if (verifyPinPreview != null && pinInput != null) {
            verifyPinPreview.setText(TransferModel.pinGroups(pinInput.getText().toString().trim()));
        }
    }

    private void setDevicesError(String msg) {
        if (devicesErrorView == null) return;
        if (msg == null || msg.trim().isEmpty()) {
            devicesErrorView.setVisibility(View.GONE);
            devicesErrorView.setText("");
        } else {
            devicesErrorView.setText(msg.trim());
            devicesErrorView.setVisibility(View.VISIBLE);
        }
    }

    private interface ReplyHandler { void onReply(TransferModel.ControlReply reply); }

    private void sendControlAsync(final String reqJson, final ReplyHandler cb) {
        new Thread(() -> {
            String raw = control(reqJson);
            TransferModel.ControlReply reply = TransferModel.parseControlReply(raw);

            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                syncMulticastLock();
                refreshStateAsync();
                if (cb != null) cb.onReply(reply);
            });
        }, "拾光控制操作").start();
    }

    private void copyText(String label, String text, String toast) {
        android.content.ClipboardManager clip = (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        if (clip != null) {
            clip.setPrimaryClip(ClipData.newPlainText(label, text));
            message(toast);
        }
    }

    // ---- Existing native send / picker / clipboard / share / SAF export flows ----

    private String audience() {
        String s = capture();
        if (s != null && s.startsWith("{")) return s;
        message(s == null ? "无法读取分享资格" : s);
        return null;
    }

    private void pick(boolean image) {
        picker = audience();
        if (picker == null) return;
        Intent i = image && Build.VERSION.SDK_INT >= 33
            ? new Intent("android.provider.action.PICK_IMAGES").setType("image/*")
            : new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType(image ? "image/*" : "*/*");
        try {
            startActivityForResult(i, PICK_FILE);
        } catch (RuntimeException e) {
            picker = null;
            message("不能打开系统选择器");
        }
    }

    private void paste() {
        String s = audience();
        if (s == null) return;
        try {
            android.content.ClipboardManager clip = (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
            Uri u = ClipboardFile.single(clip.getPrimaryClip()); // explicit tap; never request a text representation
            if (u == null) {
                message("请复制一张图片或一个有读取授权的文件，不读取文本");
                return;
            }
            offer(u, s);
        } catch (RuntimeException e) {
            message("无权粘贴此文件");
        }
    }

    private void acceptShare(Intent i) {
        if (i == null || !Intent.ACTION_SEND.equals(i.getAction())) return;
        setIntent(new Intent(this, InboxActivity.class)); // never turn a task-history relaunch into a new send
        try {
            Uri u = i.getParcelableExtra(Intent.EXTRA_STREAM);
            ClipData clip = i.getClipData();
            if (clip != null && clip.getItemCount() != 1) {
                message("请一次分享一个文件");
                return;
            }
            if (u == null && clip != null) u = clip.getItemAt(0).getUri();
            if (!ClipboardFile.allowed(u)) {
                message("请分享图片或普通文件本身，不接受文本或路径");
                return;
            }
            String s = audience();
            if (s != null) offer(u, s);
        } catch (RuntimeException e) {
            message("没有可读取的文件");
        }
    }

    @Override
    protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        acceptShare(i);
    }

    private void offer(Uri u, String s) {
        if (!ClipboardFile.allowed(u)) {
            message("没有获准的内容文件");
            return;
        }
        if (incoming != null || reading.get()) {
            message("请先完成当前导入");
            return;
        }
        incoming = u;
        ceiling = s;
        confirm();
    }

    private AlertDialog confirmDialog;

    private void confirm() {
        if (!resumed || incoming == null || confirmDialog != null) return;
        final Uri u = incoming;
        final String s = ceiling;
        String raw = s == null ? null : choose(s, "");
        if (raw == null || !raw.startsWith("[")) {
            incoming = null;
            ceiling = null;
            message(raw == null ? "无法读取原收件范围，请重新选择" : raw);
            return;
        }
        final String[] labels, ids;
        try {
            org.json.JSONArray rows = new org.json.JSONArray(raw);
            labels = new String[rows.length()];
            ids = new String[rows.length()];
            for (int i = 0; i < ids.length; i++) {
                labels[i] = rows.getJSONObject(i).getString("Label");
                ids[i] = rows.getJSONObject(i).getString("ID");
            }
        } catch (org.json.JSONException e) {
            incoming = null;
            ceiling = null;
            message("无法读取收件设备，请重新选择");
            return;
        }
        boolean[] checked = new boolean[ids.length];
        if (ids.length == 1) checked[0] = true;
        confirmDialog = new AlertDialog.Builder(this)
            .setTitle("发送到哪些设备？")
            .setMultiChoiceItems(labels, checked, (dialog, index, on) -> {
                checked[index] = on;
                boolean any = false;
                for (boolean b : checked) any |= b;
                ((AlertDialog)dialog).getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(any);
            })
            .setPositiveButton("发送", (d, w) -> {
                if (!resumed || incoming != u) return;
                org.json.JSONArray selected = new org.json.JSONArray();
                for (int i = 0; i < ids.length; i++) if (checked[i]) selected.put(ids[i]);
                incoming = null;
                ceiling = null;
                String narrowed = choose(s, selected.toString());
                if (narrowed != null && narrowed.startsWith("{")) read(u, narrowed);
                else message(narrowed == null ? "无法确认收件设备，未发送" : narrowed);
            })
            .setNegativeButton("取消", (d, w) -> cancelImport())
            .setOnCancelListener(d -> cancelImport())
            .create();
        confirmDialog.setOnDismissListener(d -> confirmDialog = null);
        confirmDialog.show();
        confirmDialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(ids.length == 1);
    }

    private void cancelImport() {
        incoming = null;
        ceiling = null;
        message("已取消，未发送");
    }

    private void read(Uri u, String s) {
        if (!enabled()) {
            message("请先在前台开启共享");
            return;
        }
        if (!reading.compareAndSet(false, true)) {
            message("已有导入正在读取");
            return;
        }
        message("正在读取获准的文件…");
        new Thread(() -> {
            File stage = new File(getCacheDir(), "mobile-import.part");
            String result;
            try {
                ContentResolver resolver = getContentResolver();
                String name = null;
                long expected = -1;
                try (Cursor c = resolver.query(u, new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
                    if (c != null && c.moveToFirst()) {
                        name = c.getString(0);
                        int ix = c.getColumnIndex(OpenableColumns.SIZE);
                        if (ix >= 0 && !c.isNull(ix)) expected = c.getLong(ix);
                    }
                } catch (UnsupportedOperationException | IllegalArgumentException ignored) {}
                if (name == null || name.isEmpty()) {
                    String type = resolver.getType(u);
                    String ext = type == null ? null : MimeTypeMap.getSingleton().getExtensionFromMimeType(type);
                    name = "共享文件." + (ext == null ? "bin" : ext);
                }
                String err;
                try (android.content.res.AssetFileDescriptor asset = resolver.openAssetFileDescriptor(u, "r")) {
                    if (asset == null) throw new IOException("无法打开文件");
                    long length = asset.getDeclaredLength();
                    if (length >= 0) expected = length;
                    android.system.StructStat st = android.system.Os.fstat(asset.getFileDescriptor());
                    if (android.system.OsConstants.S_ISREG(st.st_mode) && asset.getStartOffset() == 0 && (length < 0 || length == st.st_size)) {
                        if (expected >= 0 && expected != st.st_size) throw new IOException("提供方文件长度已改变");
                        try (ParcelFileDescriptor fd = ParcelFileDescriptor.dup(asset.getFileDescriptor())) {
                            err = submit(s, name.getBytes(StandardCharsets.UTF_8), fd.detachFd());
                        }
                    } else {
                        boolean lan = new org.json.JSONObject(s).optBoolean("LAN");
                        try (InputStream in = asset.createInputStream(); OutputStream out = new FileOutputStream(stage)) {
                            long n = DocumentCopy.copy(in, out, total -> {
                                if (!lan && total > (32L << 20)) throw new IOException("公网传输每项最多 32 MiB");
                                if (stage.getUsableSpace() < (33L << 20)) throw new IOException("本机暂存空间不足");
                                if (!enabled()) throw new IOException("共享已暂停，导入已取消");
                            });
                            if (expected >= 0 && expected != n) throw new IOException("提供方文件长度已改变");
                        }
                        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(stage, ParcelFileDescriptor.MODE_READ_ONLY)) {
                            err = submit(s, name.getBytes(StandardCharsets.UTF_8), fd.detachFd());
                        }
                    }
                }
                result = err == null ? "已加入本机发送队列" : err;
            } catch (SecurityException e) {
                result = "没有读取授权，请重新选择";
            } catch (IOException | RuntimeException | android.system.ErrnoException | org.json.JSONException e) {
                result = "读取失败：" + e.getMessage();
            } finally {
                stage.delete();
                reading.set(false);
            }
            String text = result;
            runOnUiThread(() -> {
                message(text);
                refreshStateAsync();
            });
        }, "拾光前台导入").start();
    }

    @Override
    protected void onPostResume() {
        super.onPostResume();
        resumed = true;
        confirm();
    }

    @Override
    protected void onPause() {
        if (keyInput != null) { maskKey(); permitVersion++; }
        resumed = false;
        if (confirmDialog != null) confirmDialog.cancel();
        super.onPause();
    }

    private void export(String id) {
        if (!id.matches("[0-9a-f]{64}")) return;
        new AlertDialog.Builder(this)
            .setTitle("导出收件箱文件")
            .setItems(new String[]{"保存到文件…", "分享给其他应用…"}, (dialog, choice) -> {
                if (choice == 0) chooseDocument(id); else share(id);
            })
            .setNegativeButton("取消", null)
            .show();
    }

    private void chooseDocument(String id) {
        try {
            message("请选择本机文件夹。保存时会在原名后加唯一编号，不覆盖已有文件。");
            Intent save = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).putExtra(Intent.EXTRA_LOCAL_ONLY, true);
            pendingId = id;
            startActivityForResult(save, SAVE_DOCUMENT);
        } catch (RuntimeException e) {
            pendingId = null;
            message("无法打开保存位置，文件可能已过期");
        }
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putString("saving", pendingId);
        out.putString("picker", picker);
        out.putString("ceiling", ceiling);
        out.putParcelable("incoming", incoming);
        out.putBoolean("devices", showingDevices);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == PICK_FILE) {
            String s = picker;
            picker = null;
            if (result != RESULT_OK || data == null || data.getData() == null) {
                message("已取消选择，未发送");
                return;
            }
            if (s == null) {
                message("原收件资格已失效，请重新选择");
                return;
            }
            offer(data.getData(), s);
            return;
        }
        if (request != SAVE_DOCUMENT) return;
        String id = pendingId;
        pendingId = null;
        if (result != RESULT_OK || id == null || data == null || data.getData() == null) return;
        Uri dest = data.getData();
        if (!"content".equals(dest.getScheme())) {
            message("不是系统文档位置");
            return;
        }
        if (!exporting.compareAndSet(false, true)) {
            message("已有文件正在保存");
            return;
        }
        new Thread(() -> {
            String outcome;
            try {
                outcome = "文件已保存：" + SafExport.save(getApplicationContext(), dest, InboxProvider.uri(id));
            } catch (IOException | RuntimeException e) {
                outcome = "导出未完成：" + e.getMessage();
            } finally {
                exporting.set(false);
            }
            String text = outcome;
            runOnUiThread(() -> message(text));
        }, "拾光文档导出").start();
    }

    private void message(String text) {
        transientBanner = text == null ? "" : text;
        if (latestState != null) applyState(latestState);
        Toast.makeText(getApplicationContext(), text, Toast.LENGTH_SHORT).show();
    }

    private void share(String id) {
        Uri u = InboxProvider.uri(id);
        try {
            String type = getContentResolver().getType(u);
            if (type == null) throw new IllegalArgumentException();
            Intent send = new Intent(Intent.ACTION_SEND).setType(type).putExtra(Intent.EXTRA_STREAM, u);
            send.setClipData(ClipData.newRawUri("拾光文件", u));
            send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(send, "分享拾光文件"));
        } catch (RuntimeException e) {
            Toast.makeText(this, "文件不可用或已过期", Toast.LENGTH_SHORT).show();
        }
    }

    @Override
    public void onStart() {
        super.onStart();
        if (cm != null) {
            cm.registerDefaultNetworkCallback(changes);
            refreshLinks();
        }
        resumeNetwork();
        if (rootFrame != null) {
            handler.removeCallbacks(pollTask);
            handler.post(pollTask);
        }
    }

    @Override
    public void onStop() {
        handler.removeCallbacks(pollTask);
        if (cm != null) {
            cm.unregisterNetworkCallback(changes);
            networks("");
        }
        if (lock != null && lock.isHeld()) lock.release();
        suspendNetwork();
        super.onStop();
    }

    @Override
    public void onDestroy() {
        if (destDialog != null && destDialog.isShowing()) destDialog.dismiss();
        previews.shutdownNow();
        if (!isChangingConfigurations()) closePanel();
        super.onDestroy();
    }

    // ---- UI helpers & diff signatures ----

    private LinearLayout makeCard() {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(TransferDrawables.roundRectStroke(
            TransferDrawables.BG_WHITE, TransferDrawables.DIVIDER, dp(1), dp(14)));
        card.setPadding(dp(16), dp(14), dp(16), dp(14));
        return card;
    }

    private LinearLayout.LayoutParams cardMargin() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.bottomMargin = dp(12);
        return lp;
    }

    private TextView makeSectionTitle(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setTextColor(TransferDrawables.INK);
        return tv;
    }

    private TextView makeFieldLabel(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        tv.setTextColor(TransferDrawables.INK_MUTED);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.topMargin = dp(10);
        lp.bottomMargin = dp(4);
        tv.setLayoutParams(lp);
        return tv;
    }

    private EditText makeEditText(String hint, int inputType) {
        EditText et = new EditText(this);
        et.setHint(hint);
        et.setInputType(inputType);
        et.setSingleLine(true);
        et.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        et.setTextColor(TransferDrawables.INK);
        et.setHintTextColor(TransferDrawables.INK_MUTED);
        et.setBackground(TransferDrawables.roundRectStroke(
            TransferDrawables.BG_PAGE, TransferDrawables.DIVIDER, dp(1), dp(8)));
        et.setPadding(dp(10), dp(10), dp(10), dp(10));
        return et;
    }

    private Button makeGhostButton(String text, int color) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setText(text);
        b.setTextColor(color);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        b.setBackgroundColor(Color.TRANSPARENT);
        b.setPadding(dp(10), dp(6), dp(10), dp(6));
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(dp(36));
        b.setMinimumHeight(dp(36));
        b.setStateListAnimator(null);
        return b;
    }

    private Button makeSubtleButton(String text) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setText(text);
        b.setTextColor(TransferDrawables.INK);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        b.setBackground(TransferDrawables.roundRectStroke(
            TransferDrawables.BG_SOFT, TransferDrawables.DIVIDER, dp(1), dp(8)));
        b.setPadding(dp(12), dp(6), dp(12), dp(6));
        b.setStateListAnimator(null);
        return b;
    }

    private View makeDivider() {
        View v = new View(this);
        v.setBackgroundColor(TransferDrawables.DIVIDER);
        v.setLayoutParams(new LinearLayout.LayoutParams(-1, dp(1)));
        return v;
    }

    private static String computeFeedSignature(TransferModel.State s, List<TransferModel.FeedEntry> feed) {
        StringBuilder sb = new StringBuilder();
        sb.append(s.on).append('|').append(s.stopPending).append('|').append(s.peers.size()).append(';');
        for (TransferModel.FeedEntry e : feed) {
            sb.append(e.key).append(':').append(e.name).append(':').append(e.created);
            if (e.isOutgoing) {
                for (TransferModel.DeliveryRow r : e.outgoing.rows) {
                    sb.append('/').append(r.id).append(',').append(r.status).append(',')
                        .append(r.sent).append(',').append(r.total).append(',').append(r.cancelable);
                }
            } else {
                sb.append('/').append(e.inbox.size);
            }
            sb.append(';');
        }
        return sb.toString();
    }

    private static String computePeersSignature(List<TransferModel.PeerInfo> peers) {
        StringBuilder sb = new StringBuilder();
        for (TransferModel.PeerInfo p : peers) {
            sb.append(p.pin).append('|').append(p.address).append('|').append(p.mode)
                .append('|').append(p.keyed).append('|').append(p.status).append(';');
        }
        return sb.toString();
    }

    private static String computeFoundSignature(List<TransferModel.FoundPeer> found) {
        StringBuilder sb = new StringBuilder();
        for (TransferModel.FoundPeer f : found) {
            sb.append(f.pin).append('|').append(f.address).append(';');
        }
        return sb.toString();
    }
}
