package lk.skilltech.prayer;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.database.sqlite.SQLiteDatabase;
import android.database.sqlite.SQLiteOpenHelper;
import android.graphics.Color;
import android.net.Uri;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.wifi.WifiManager;
import android.net.wifi.WifiConfiguration;
import android.net.wifi.WifiNetworkSpecifier;
import android.Manifest;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.util.Base64;
import android.view.View;
import android.webkit.*;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.time.LocalDate;
import java.util.Arrays;
import java.util.UUID;
import java.net.HttpURLConnection;
import java.net.URL;
import javax.crypto.SecretKeyFactory;
import javax.crypto.spec.PBEKeySpec;
import org.json.*;

public class MainActivity extends Activity {
    private static final String HOME="https://appassets.androidplatform.net/";
    private WebView web;
    private Store store;
    private SharedPreferences prefs;
    private StaffAccounts staff;
    private AttendanceStore attendance;
    private DriveConnection drive;
    private CentralSync central;
    private volatile String localDeviceUsername="admin";
    private volatile String localDevicePassword="79159746";
    private volatile Network deviceNetwork;
    private ConnectivityManager.NetworkCallback deviceNetworkCallback;
    private static final String DEVICE_SSID="SmartPrayer-Device";
    private static final String DEVICE_WIFI_PASSWORD="PrayerDevice26";
    private String exportFrom="",exportTo="";
    private boolean choosingDocument;
    private volatile boolean restoreInProgress;
    private char[] pendingRestorePassword;
    private long backgroundAt;
    private final android.os.Handler syncHandler=new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable foregroundSync=new Runnable(){
        public void run(){if(central!=null && staff!=null && staff.signedIn() && !restoreInProgress)central.requestSync();syncHandler.postDelayed(this,120000);}
    };
    private static final int EXPORT=100, IMPORT=101, EXPORT_ATTENDANCE=102, RESTORE_BACKUP=103, REPAIR=104;

    static final class Store extends SQLiteOpenHelper {
        Store(Context c){super(c,"students.sqlite",null,7);}
        public void onCreate(SQLiteDatabase db){
            db.execSQL("CREATE TABLE students(id TEXT PRIMARY KEY, admission TEXT COLLATE NOCASE UNIQUE NOT NULL, name TEXT NOT NULL, group_name TEXT NOT NULL, enrolled TEXT NOT NULL, active INTEGER NOT NULL)");
            StaffAccounts.schema(db);
            db.execSQL("ALTER TABLE staff ADD COLUMN archived INTEGER NOT NULL DEFAULT 0");
            StaffAccounts.invitationSchema(db);
            AttendanceStore.schema(db);
            db.execSQL("ALTER TABLE students ADD COLUMN fingerprint_number INTEGER");
            db.execSQL("CREATE UNIQUE INDEX IF NOT EXISTS idx_students_fp_num ON students(fingerprint_number) WHERE fingerprint_number IS NOT NULL");
        }
        private boolean hasColumn(SQLiteDatabase db,String table,String column){
            try(Cursor c=db.rawQuery("PRAGMA table_info("+table+")",null)){
                while(c.moveToNext())if(column.equals(c.getString(c.getColumnIndexOrThrow("name"))))return true;
            }
            return false;
        }
        public void onUpgrade(SQLiteDatabase db,int from,int to){
            if(from<1||from>6||to!=7)throw new IllegalStateException("Unsupported database version");
            // Migrations are deliberately idempotent: older releases may already
            // have added one of these columns before a later migration failed.
            if(from==1)StaffAccounts.schema(db);
            StaffAccounts.invitationSchema(db);
            AttendanceStore.schema(db);
            if(!hasColumn(db,"staff","archived"))
                db.execSQL("ALTER TABLE staff ADD COLUMN archived INTEGER NOT NULL DEFAULT 0");
            if(!hasColumn(db,"students","fingerprint_number"))
                db.execSQL("ALTER TABLE students ADD COLUMN fingerprint_number INTEGER");
            db.execSQL("CREATE UNIQUE INDEX IF NOT EXISTS idx_students_fp_num ON students(fingerprint_number) WHERE fingerprint_number IS NOT NULL");
            db.execSQL("CREATE TABLE IF NOT EXISTS device_events(event_key TEXT PRIMARY KEY, device_id TEXT NOT NULL, sequence INTEGER NOT NULL, student_number INTEGER NOT NULL, slot INTEGER NOT NULL, confidence INTEGER NOT NULL, timestamp_ms INTEGER NOT NULL, raw_json TEXT NOT NULL, import_status TEXT NOT NULL DEFAULT 'PENDING', imported_at INTEGER NOT NULL)");
        }
    }

    @Override public void onCreate(Bundle state){
        super.onCreate(state);
        prefs=getSharedPreferences("private",MODE_PRIVATE);
        store=new Store(this);
        staff=new StaffAccounts(store.getWritableDatabase(),prefs);
        attendance=new AttendanceStore(store.getWritableDatabase(),staff);
        drive=new DriveConnection(this,prefs,(message,success)->{
            if(!isDestroyed() && web!=null)
                web.evaluateJavascript("window.onDriveUpdate && window.onDriveUpdate("+JSONObject.quote(message)+","+success+")",null);
        },passphrase->new BackupArchive(store.getReadableDatabase()).create(getCacheDir(),passphrase));
        central=new CentralSync(this,store,(event,data)->{
            if(!isDestroyed() && web!=null)web.evaluateJavascript(
                "window.onCentralUpdate && window.onCentralUpdate("+JSONObject.quote(event)+","+data.toString()+")",null);
        });
        getWindow().setStatusBarColor(Color.rgb(17,45,72));
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_SECURE);
        web=new WebView(this);
        android.widget.FrameLayout frame=new android.widget.FrameLayout(this);
        frame.addView(web);
        frame.setOnApplyWindowInsetsListener((v,in)->{
            v.setPadding(in.getSystemWindowInsetLeft(),in.getSystemWindowInsetTop(),in.getSystemWindowInsetRight(),in.getSystemWindowInsetBottom());
            return in.consumeSystemWindowInsets();
        });
        setContentView(frame);
        WebSettings settings=web.getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setJavaScriptCanOpenWindowsAutomatically(false);
        // WebView does not provide the app's JavaScript confirm() dialogs unless
        // the host handles them. The UI uses confirm() before sensitive actions,
        // including encrypted backup upload and restore.
        web.setWebChromeClient(new WebChromeClient(){
            @Override public boolean onJsConfirm(WebView view,String url,String message,JsResult result){
                new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setPositiveButton(android.R.string.ok,(dialog,which)->result.confirm())
                    .setNegativeButton(android.R.string.cancel,(dialog,which)->result.cancel())
                    .setOnCancelListener(dialog->result.cancel())
                    .show();
                return true;
            }

            @Override public boolean onJsAlert(WebView view,String url,String message,JsResult result){
                new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setPositiveButton(android.R.string.ok,(dialog,which)->result.confirm())
                    .setOnCancelListener(dialog->result.confirm())
                    .show();
                return true;
            }
        });
        web.setWebViewClient(new WebViewClient(){
            @Override public boolean shouldOverrideUrlLoading(WebView v,WebResourceRequest r){return true;}
            @Override public WebResourceResponse shouldInterceptRequest(WebView v,WebResourceRequest r){
                String url=r.getUrl().toString();
                String file=url.equals(HOME)?"index.html":url.equals(HOME+"app.js")?"app.js":url.equals(HOME+"style.css")?"style.css":url.equals(HOME+"mosque.png")?"mosque.png":null;
                if(file!=null)try{
                    return new WebResourceResponse(file.endsWith(".html")?"text/html":file.endsWith(".js")?"application/javascript":file.endsWith(".png")?"image/png":"text/css","UTF-8",getAssets().open(file));
                }catch(IOException ignored){}
                return new WebResourceResponse("text/plain","UTF-8",new ByteArrayInputStream(new byte[0]));
            }
        });
        web.addJavascriptInterface(new Bridge(),"Phone");
        web.loadUrl(HOME);
    }

    @Override public void onStop(){syncHandler.removeCallbacks(foregroundSync);super.onStop();backgroundAt=android.os.SystemClock.elapsedRealtime();}
    @Override public void onStart(){super.onStart();syncHandler.removeCallbacks(foregroundSync);syncHandler.postDelayed(foregroundSync,15000);if(staff.signedIn() && !staff.remembered() && !choosingDocument && backgroundAt!=0 && android.os.SystemClock.elapsedRealtime()-backgroundAt>60000){staff.logout();web.reload();}}
    @Override public void onBackPressed(){web.evaluateJavascript("window.back ? window.back() : false",v->{if(!"true".equals(v))super.onBackPressed();});}
    @Override public void onDestroy(){syncHandler.removeCallbacks(foregroundSync);clearPendingRestorePassword();web.removeJavascriptInterface("Phone");web.destroy();store.close();super.onDestroy();}

    private void requireUnlock(){if(!staff.signedIn())throw new IllegalStateException("Unlock the register first.");}
    static byte[] hash(String pass,byte[] salt) throws Exception{
        PBEKeySpec spec=new PBEKeySpec(pass.toCharArray(),salt,210000,256);
        try{return SecretKeyFactory.getInstance("PBKDF2WithHmacSHA256").generateSecret(spec).getEncoded();}
        finally{spec.clearPassword();}
    }
    private String pack(Object result,String error){
        JSONObject obj=new JSONObject();
        try{if(error!=null)obj.put("error",error);else obj.put("data",result);}catch(JSONException ignored){}
        return obj.toString();
    }
    public final class Bridge {
        @JavascriptInterface public String call(String action,String payload){
            try{
                JSONObject d=new JSONObject(payload);
                switch(action){
                case "state":return pack(staff.state(),null);
                case "signup":return pack(staff.signup(d),null);
                case "login":staff.login(d);return pack(true,null);
                case "lock":staff.logout();return pack(true,null);
                case "pending":return pack(staff.pending(),null);
                case "approve":staff.approve(d.getString("id"));return pack(true,null);
                case "activity":return pack(staff.activity(),null);
                }
                requireUnlock();
                switch(action){
                case "list":return pack(roster(),null);
                case "centralStatus":return pack(central.status(),null);
                case "centralLogin":central.login(d.getString("server"),d.getString("username"),d.getString("password"));return pack(true,null);
                case "centralRegister":central.register(d.getString("server"),d.getString("username"),d.getString("password"),d.getString("code"));return pack(true,null);
                case "centralLogout":central.logout();return pack(true,null);
                case "centralInvite":central.invite();return pack(true,null);
                case "centralRefresh":central.refresh();return pack(true,null);
                case "centralUpload":central.upload();return pack(true,null);
                case "centralCreateDevice":central.createDevice(d.getString("name"));return pack(true,null);
                case "centralDeviceList":return pack(central.deviceList(),null);
                case "centralDriveConnect":central.connectInstitutionDrive();return pack(true,null);
                case "centralDriveBackup":central.backupInstitutionDrive();return pack(true,null);
                case "driveStatus":return pack(drive.status(),null);
                case "driveConnect":
                    if(!staff.state().optBoolean("admin",false))throw new IllegalStateException("Administrator access required.");
                    runOnUiThread(()->drive.connectAndTest());return pack(true,null);
                case "driveBackup":
                    if(!staff.state().optBoolean("admin",false))throw new IllegalStateException("Administrator access required.");
                    String password=d.getString("password");
                    if(password.length()<12||password.length()>128)
                        throw new IllegalArgumentException("Backup password must be 12–128 characters.");
                    runOnUiThread(()->drive.backup(password.toCharArray()));
                    return pack(true,null);
                case "driveRestore":
                    if(!staff.state().optBoolean("admin",false))throw new IllegalStateException("Administrator access required.");
                    String recoveryPassword=d.getString("password");
                    if(recoveryPassword.length()<12||recoveryPassword.length()>128)
                        throw new IllegalArgumentException("Backup password must be 12–128 characters.");
                    if(choosingDocument||restoreInProgress)throw new IllegalStateException("A file selection or restore is already in progress.");
                    runOnUiThread(()->{clearPendingRestorePassword();pendingRestorePassword=recoveryPassword.toCharArray();pickBackupRestore();});
                    return pack(true,null);
                case "appSigning":return pack(new JSONObject().put("package",getPackageName()).put("sha1",appSha1()),null);
                case "copySigning":runOnUiThread(()->{android.content.ClipboardManager c=(android.content.ClipboardManager)getSystemService(CLIPBOARD_SERVICE);c.setPrimaryClip(android.content.ClipData.newPlainText("Smart Prayer SHA-1",appSha1()));toast("APK SHA-1 copied.");});return pack(true,null);
                case "overview":return pack(attendance.overview(),null);
                case "schedules":return pack(attendance.schedules(),null);
                case "scheduleSave":attendance.saveSchedule(d);central.requestSync();return pack(true,null);
                case "events":return pack(attendance.events(),null);
                case "eventSave":attendance.saveEvent(d);central.requestSync();return pack(true,null);
                case "eventCancel":attendance.cancelEvent(d);return pack(true,null);
                case "attendanceMark":attendance.mark(d);central.requestSync();return pack(true,null);
                case "attendanceList":return pack(attendance.attendance(d),null);
                case "attendanceAudit":return pack(attendance.audit(d),null);
                case "inviteGenerate":return pack(staff.generateInvite(),null);
                case "invitations":return pack(staff.invitations(),null);
                case "inviteRevoke":staff.revokeInvite(d.getString("id"));return pack(true,null);
                case "staffList":return pack(staff.members(),null);
                case "staffAccess":staff.setAccess(d.getString("id"),d.optBoolean("active"));return pack(true,null);
                case "attendanceExport":exportFrom=d.optString("from","");exportTo=d.optString("to","");runOnUiThread(()->pickAttendance());return pack(true,null);
                case "save":save(d,staff.identity());central.requestSync();return pack(true,null);
                case "export":case "import":
                    runOnUiThread(()->pick(action.equals("export")));return pack(true,null);
                case "repairClasses":
                    staff.requireAdminAccess();
                    runOnUiThread(()->pickRepair());
                    return pack(true,null);
                case "deviceConnect":
                    staff.requireAdminAccess();
                    return pack(connectLocalDevice("admin","79159746"),null);
                case "deviceConnectAuto":
                    staff.requireAdminAccess();
                    runOnUiThread(()->startLocalDeviceConnection());
                    return pack("Wi-Fi connection requested. Approve Android connection prompt if shown.",null);
                case "deviceStatus":
                    staff.requireAdminAccess();
                    return pack(new JSONObject(deviceRequest("GET","/status",null,false)),null);
                case "deviceScanStart":
                    staff.requireAdminAccess();
                    // Set the ESP32 RTC from the Android clock immediately before
                    // every scheduled scanning session. Never record a scan with
                    // timestamp_ms=0 because it cannot be assigned to a prayer/event.
                    deviceRequest("POST","/time","unix="+(System.currentTimeMillis()/1000L),true);
                    return pack(deviceRequest("POST","/rapid/start","",true),null);
                case "deviceScanStop":
                    staff.requireAdminAccess();
                    return pack(deviceRequest("POST","/rapid/stop","",true),null);
                case "deviceEnroll":
                    staff.requireAdminAccess();
                    int fingerprintNumber=d.getInt("number");
                    if(fingerprintNumber<1||fingerprintNumber>750)throw new IllegalArgumentException("Student fingerprint number must be between 1 and 750.");
                    try(Cursor fp=store.getReadableDatabase().rawQuery("SELECT id FROM students WHERE fingerprint_number=? AND active=1",new String[]{String.valueOf(fingerprintNumber)})){
                        if(!fp.moveToFirst())throw new IllegalArgumentException("No active student is assigned fingerprint number "+fingerprintNumber+".");
                    }
                    return pack(deviceRequest("POST","/enroll","student="+fingerprintNumber,true),null);
                case "deviceEnrollByAdmission":
                    staff.requireAdminAccess();
                    String admission=d.getString("admission").trim();
                    int enrollNumber=studentFingerprintNumber(admission,true);
                    boolean second=d.optBoolean("secondary",false);
                    deviceRequest("POST","/settings/secondary","enabled="+(second?"1":"0"),true);
                    return pack(deviceRequest("POST","/enroll","student="+enrollNumber,true),null);
                case "deviceDelete":
                    staff.requireAdminAccess();
                    int deleteNumber=studentFingerprintNumber(d.getString("admission").trim(),false);
                    return pack(deviceRequest("POST","/delete","student="+deleteNumber,true),null);
                case "deviceDeleteAll":
                    staff.requireAdminAccess();
                    return pack(deviceRequest("POST","/delete-all","",true),null);
                case "deviceSecondary":
                    staff.requireAdminAccess();
                    return pack(deviceRequest("POST","/settings/secondary","enabled="+(d.optBoolean("enabled")?"1":"0"),true),null);
                case "deviceImport":
                    // Every authenticated staff member may receive live attendance
                    // updates. Device administration (enrollment/deletion/settings)
                    // remains admin-only; importing the read-only attendance journal
                    // must not be blocked for ordinary staff dashboard sessions.
                    String journal=deviceRequest("GET","/api/attendance",null,true);
                    return pack(attendance.importDeviceJournal(journal),null);
                case "fingerprintOpen":
                    staff.requireAdminAccess();
                    throw new IllegalStateException("Open Settings and connect to the ESP32 device before registering fingerprints.");
                default:throw new IllegalArgumentException("Unknown operation.");
                }
            }catch(android.database.sqlite.SQLiteConstraintException e){return pack(null,"This admission number is already in use.");}
            catch(IllegalArgumentException|IllegalStateException e){return pack(null,e.getMessage());}
            catch(Exception e){
                String message=e.getMessage();
                if(message==null||message.trim().isEmpty())message=e.getClass().getSimpleName();
                if(action.startsWith("device"))return pack(null,"ESP32: "+message);
                return pack(null,"Could not complete this operation.");
            }
        }
    }


    // Route local ESP32 requests over Wi-Fi even when Android keeps mobile data active.
    private HttpURLConnection openDeviceConnection(String path) throws IOException {
        URL url=new URL("http://192.168.4.1"+path);
        ConnectivityManager cm=(ConnectivityManager)getSystemService(CONNECTIVITY_SERVICE);
        if(cm==null)throw new IOException("Android network service is unavailable.");
        Network preferred=deviceNetwork;
        if(preferred!=null){
            java.net.URLConnection connection=preferred.openConnection(url);
            if(connection instanceof HttpURLConnection)return (HttpURLConnection)connection;
        }
        for(Network network:cm.getAllNetworks()){
            NetworkCapabilities caps=cm.getNetworkCapabilities(network);
            if(caps!=null && caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)){
                java.net.URLConnection connection=network.openConnection(url);
                if(connection instanceof HttpURLConnection)return (HttpURLConnection)connection;
            }
        }
        throw new IOException("ESP32 Wi-Fi is not connected. Tap Connect to ESP32 and approve the Android connection prompt.");
    }

    private String deviceRequest(String method,String path,String body,boolean authenticated) throws Exception {
        HttpURLConnection c=openDeviceConnection(path);
        try{
            c.setRequestMethod(method);c.setConnectTimeout(7000);c.setReadTimeout(path.equals("/delete-all")?60000:25000);c.setUseCaches(false);
            c.setInstanceFollowRedirects(false);
            if(authenticated){
                if(localDeviceUsername.isEmpty()||localDevicePassword.isEmpty())throw new IllegalStateException("Connect to the ESP32 first and enter its device administrator password.");
                c.setRequestProperty("X-Device-User",localDeviceUsername);
                c.setRequestProperty("X-Device-Password",localDevicePassword);
            }
            if(body!=null){
                c.setDoOutput(true);
                c.setRequestProperty("Content-Type","application/x-www-form-urlencoded; charset=UTF-8");
                byte[] bytes=body.getBytes(StandardCharsets.UTF_8);
                c.setFixedLengthStreamingMode(bytes.length);
                try(OutputStream os=c.getOutputStream()){os.write(bytes);}
            }
            int code=c.getResponseCode();
            InputStream stream=code>=200&&code<400?c.getInputStream():c.getErrorStream();
            StringBuilder out=new StringBuilder();
            if(stream!=null)try(BufferedReader br=new BufferedReader(new InputStreamReader(stream,StandardCharsets.UTF_8))){
                String line;while((line=br.readLine())!=null){out.append(line).append('\n');if(out.length()>5000000)throw new IOException("ESP32 response is too large.");}
            }
            if(code<200||code>=300)throw new IllegalStateException("HTTP "+code+(out.length()>0?": "+out.toString().trim():" (empty response)"));
            return out.toString().trim();
        }finally{c.disconnect();}
    }
    private synchronized int studentFingerprintNumber(String admission,boolean requireActive) throws Exception {
        if(admission==null||admission.trim().isEmpty())
            throw new IllegalArgumentException("Enter the student index/admission number.");
        SQLiteDatabase db=store.getWritableDatabase();
        db.beginTransaction();
        try {
            String studentId=null;
            int active=0;
            Integer assigned=null;
            try(Cursor c=db.rawQuery("SELECT id,active,fingerprint_number FROM students WHERE admission=?",
                    new String[]{admission.trim()})){
                if(!c.moveToFirst())
                    throw new IllegalArgumentException("No student has index number "+admission+".");
                studentId=c.getString(0);
                active=c.getInt(1);
                if(!c.isNull(2))assigned=c.getInt(2);
            }
            if(requireActive && active!=1)
                throw new IllegalArgumentException("This student is inactive. Activate the student before registering a fingerprint.");
            int number;
            if(assigned!=null){
                number=assigned;
            }else{
                // Older/imported records may pre-date the fingerprint_number
                // column. Allocate the first unused slot without changing any
                // student's existing assignment.
                int next=1;
                try(Cursor used=db.rawQuery("SELECT fingerprint_number FROM students WHERE fingerprint_number IS NOT NULL ORDER BY fingerprint_number",null)){
                    while(used.moveToNext()){
                        int value=used.getInt(0);
                        if(value==next)next++;
                        else if(value>next)break;
                    }
                }
                if(next>750)
                    throw new IllegalArgumentException("All 750 fingerprint slots are assigned. No free slot is available.");
                ContentValues values=new ContentValues();
                values.put("fingerprint_number",next);
                if(db.update("students",values,"id=? AND fingerprint_number IS NULL",new String[]{studentId})!=1)
                    throw new IllegalStateException("Could not safely assign a fingerprint slot to this student. Try again.");
                number=next;
            }
            if(number<1||number>750)
                throw new IllegalArgumentException("Invalid fingerprint slot assigned to this student.");
            db.setTransactionSuccessful();
            return number;
        } finally {
            db.endTransaction();
        }
    }

    private void notifyDeviceConnection(String message,boolean success){
        runOnUiThread(()->{if(web!=null&&!isDestroyed())web.evaluateJavascript("window.onDeviceConnected && window.onDeviceConnected("+JSONObject.quote(message)+","+success+")",null);});
    }

    private void finishAutomaticDeviceConnection(Network network){
        deviceNetwork=network;
        new Thread(()->{
            try{
                JSONObject auth=new JSONObject(deviceRequest("GET","/student-lookup?student_id=1",null,true));
                if(!auth.optBoolean("ok"))throw new IllegalStateException("ESP32 rejected the built-in device login.");
                String clockMessage="Device clock synchronized";
                try{deviceRequest("POST","/time","unix="+(System.currentTimeMillis()/1000L),true);}
                catch(Exception ex){clockMessage="Connected; clock sync unavailable: "+ex.getMessage();}
                JSONObject status=new JSONObject(deviceRequest("GET","/status",null,false));
                status.put("clock_message",clockMessage);
                notifyDeviceConnection(status.toString(),true);
            }catch(Exception ex){deviceNetwork=null;notifyDeviceConnection(ex.getMessage()==null?"ESP32 connection failed.":ex.getMessage(),false);}
        }).start();
    }

    private void startLocalDeviceConnection(){
        localDeviceUsername="admin";localDevicePassword="79159746";
        ConnectivityManager cm=(ConnectivityManager)getSystemService(CONNECTIVITY_SERVICE);
        if(cm==null){notifyDeviceConnection("Android network service is unavailable.",false);return;}
        if(Build.VERSION.SDK_INT>=29){
            if(Build.VERSION.SDK_INT>=33 && checkSelfPermission(Manifest.permission.NEARBY_WIFI_DEVICES)!=PackageManager.PERMISSION_GRANTED){requestPermissions(new String[]{Manifest.permission.NEARBY_WIFI_DEVICES},7101);return;}
            if(Build.VERSION.SDK_INT<33 && checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)!=PackageManager.PERMISSION_GRANTED){requestPermissions(new String[]{Manifest.permission.ACCESS_FINE_LOCATION},7101);return;}
            try{if(deviceNetworkCallback!=null)cm.unregisterNetworkCallback(deviceNetworkCallback);}catch(Exception ignored){}
            WifiNetworkSpecifier specifier=new WifiNetworkSpecifier.Builder().setSsid(DEVICE_SSID).setWpa2Passphrase(DEVICE_WIFI_PASSWORD).build();
            NetworkRequest request=new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).setNetworkSpecifier(specifier).build();
            deviceNetworkCallback=new ConnectivityManager.NetworkCallback(){
                @Override public void onAvailable(Network network){finishAutomaticDeviceConnection(network);}
                @Override public void onLost(Network network){if(deviceNetwork==network)deviceNetwork=null;}
                @Override public void onUnavailable(){notifyDeviceConnection("Android could not connect to SmartPrayer-Device.",false);}
            };
            try{cm.requestNetwork(request,deviceNetworkCallback,30000);}catch(Exception e){notifyDeviceConnection(e.getMessage(),false);}
        }else{
            if(checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)!=PackageManager.PERMISSION_GRANTED){requestPermissions(new String[]{Manifest.permission.ACCESS_FINE_LOCATION},7101);return;}
            try{
                WifiManager wm=(WifiManager)getApplicationContext().getSystemService(WIFI_SERVICE);
                if(wm==null)throw new IllegalStateException("Wi-Fi service unavailable.");
                WifiConfiguration config=new WifiConfiguration();
                config.SSID="\""+DEVICE_SSID+"\"";config.preSharedKey="\""+DEVICE_WIFI_PASSWORD+"\"";
                config.allowedKeyManagement.set(WifiConfiguration.KeyMgmt.WPA_PSK);
                int id=wm.addNetwork(config);
                if(id<0){for(WifiConfiguration existing:wm.getConfiguredNetworks()){if(existing!=null&&config.SSID.equals(existing.SSID)){id=existing.networkId;break;}}}
                if(id<0)throw new IllegalStateException("Android could not add the ESP32 Wi-Fi network.");
                wm.disconnect();wm.enableNetwork(id,true);wm.reconnect();
                new android.os.Handler(getMainLooper()).postDelayed(()->{
                    for(Network n:cm.getAllNetworks()){NetworkCapabilities caps=cm.getNetworkCapabilities(n);if(caps!=null&&caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)){finishAutomaticDeviceConnection(n);return;}}
                    notifyDeviceConnection("Waiting for Android to join SmartPrayer-Device. Check that Wi-Fi is enabled.",false);
                },5000);
            }catch(Exception e){notifyDeviceConnection(e.getMessage(),false);}
        }
    }

    @Override public void onRequestPermissionsResult(int requestCode,String[] permissions,int[] grantResults){
        super.onRequestPermissionsResult(requestCode,permissions,grantResults);
        if(requestCode==7101){if(grantResults.length>0&&grantResults[0]==PackageManager.PERMISSION_GRANTED)startLocalDeviceConnection();else notifyDeviceConnection("Permission is required for Android to connect to the ESP32 Wi-Fi.",false);}
    }

    private JSONObject connectLocalDevice(String username,String password) throws Exception {
        String oldUser=localDeviceUsername,oldPass=localDevicePassword;
        localDeviceUsername=username.trim();localDevicePassword=password;
        try{
            JSONObject auth=new JSONObject(deviceRequest("GET","/student-lookup?student_id=1",null,true));
            if(!auth.optBoolean("ok"))throw new IllegalStateException("ESP32 rejected the administrator login.");
            String clockMessage="Device clock synchronized";
            try{deviceRequest("POST","/time","unix="+(System.currentTimeMillis()/1000L),true);}
            catch(Exception ex){clockMessage="Connected, but clock sync failed: "+ex.getMessage();}
            JSONObject status=new JSONObject(deviceRequest("GET","/status",null,false));
            status.put("clock_message",clockMessage);
            return status;
        }catch(Exception e){localDeviceUsername=oldUser;localDevicePassword=oldPass;throw e;}
    }

    private String appSha1(){
        try{
            android.content.pm.PackageInfo info;
            android.content.pm.Signature[] signatures;
            if(android.os.Build.VERSION.SDK_INT>=28){
                info=getPackageManager().getPackageInfo(getPackageName(),android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES);
                signatures=info.signingInfo.getApkContentsSigners();
            }else{
                info=getPackageManager().getPackageInfo(getPackageName(),android.content.pm.PackageManager.GET_SIGNATURES);
                signatures=info.signatures;
            }
            byte[] digest=java.security.MessageDigest.getInstance("SHA-1").digest(signatures[0].toByteArray());
            StringBuilder b=new StringBuilder();
            for(byte part:digest){if(b.length()>0)b.append(':');b.append(String.format(java.util.Locale.US,"%02X",part&255));}
            return b.toString();
        }catch(Exception e){return "Unavailable ("+e.getClass().getSimpleName()+")";}
    }

    private JSONArray roster() throws JSONException{
        JSONArray result=new JSONArray();
        try(Cursor c=store.getReadableDatabase().rawQuery("SELECT id,admission,name,group_name,enrolled,active,fingerprint_number FROM students ORDER BY name COLLATE NOCASE,admission",null)){
            while(c.moveToNext()){
                JSONObject s=new JSONObject();
                for(int i=0;i<5;i++)s.put(c.getColumnName(i),c.getString(i));
                s.put("active",c.getInt(5)==1);s.put("fingerprint_number",c.isNull(6)?JSONObject.NULL:c.getInt(6));result.put(s);
            }
        }
        return result;
    }
    private String field(JSONObject d,String key,int max)throws JSONException{
        String value=d.getString(key).trim();
        if(value.isEmpty()||value.length()>max)throw new IllegalArgumentException("Check the "+key+" field.");
        return value;
    }
    private void save(JSONObject d,String actor)throws JSONException{
        staff.requireAdminAccess();
        ContentValues v=new ContentValues();
        v.put("name",field(d,"name",120));v.put("admission",field(d,"admission",60));v.put("group_name",field(d,"group_name",80));
        String date=field(d,"enrolled",10);
        try{LocalDate.parse(date);}catch(java.time.DateTimeException e){throw new IllegalArgumentException("Choose a valid enrollment date.");}
        v.put("enrolled",date);v.put("active",d.getBoolean("active")?1:0);
        String fn=d.optString("fingerprint_number","").trim();
        Integer requestedFingerprint=null;
        if(!fn.isEmpty()){
            try{requestedFingerprint=Integer.parseInt(fn);if(requestedFingerprint<1||requestedFingerprint>750)throw new NumberFormatException();}
            catch(NumberFormatException e){throw new IllegalArgumentException("Fingerprint number must be between 1 and 750.");}
        }
        SQLiteDatabase db=store.getWritableDatabase();
        db.beginTransaction();
        try{
        String studentId=d.optString("id");
        if(requestedFingerprint!=null){
            v.put("fingerprint_number",requestedFingerprint);
        }else{
            // Keep an existing student's assigned number stable. New students receive the first free number.
            Integer existingFingerprint=null;
            if(!studentId.isEmpty()){
                try(Cursor old=db.rawQuery("SELECT fingerprint_number FROM students WHERE id=?",new String[]{studentId})){
                    if(old.moveToFirst()&&!old.isNull(0))existingFingerprint=old.getInt(0);
                }
            }
            if(existingFingerprint!=null){
                v.put("fingerprint_number",existingFingerprint);
            }else{
                int next=1;
                try(Cursor used=db.rawQuery("SELECT fingerprint_number FROM students WHERE fingerprint_number IS NOT NULL ORDER BY fingerprint_number",null)){
                    while(used.moveToNext()){
                        int value=used.getInt(0);
                        if(value==next)next++;
                        else if(value>next)break;
                    }
                }
                if(next>750)throw new IllegalArgumentException("All 750 fingerprint numbers are assigned. Remove or archive a student before adding another.");
                v.put("fingerprint_number",next);
            }
        }
        if(studentId.isEmpty()){v.put("id",UUID.randomUUID().toString());db.insertOrThrow("students",null,v);}
        else if(db.update("students",v,"id=?",new String[]{studentId})!=1)throw new IllegalArgumentException("Student no longer exists.");
        staff.record(actor,d.optString("id").isEmpty()?"Added student":"Updated student",v.getAsString("admission"));
        db.setTransactionSuccessful();
        }finally{db.endTransaction();}
    }
    private void toast(String msg){Toast.makeText(this,msg,Toast.LENGTH_LONG).show();}
    private void pickBackupRestore(){
        if(!staff.signedIn()||pendingRestorePassword==null){
            clearPendingRestorePassword();
            notifyBackupRestore("Restore cancelled because the recovery session expired.",false);
            return;
        }
        Intent intent=new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_TITLE,"Choose Smart Prayer encrypted backup (.spab)");
        try{
            choosingDocument=true;
            startActivityForResult(intent,RESTORE_BACKUP);
        }catch(android.content.ActivityNotFoundException e){
            choosingDocument=false;
            clearPendingRestorePassword();
            notifyBackupRestore("No Android document picker is available on this phone.",false);
        }
    }

    private void handleBackupRestoreResult(int result,Intent data){
        choosingDocument=false;
        char[] password=pendingRestorePassword;
        pendingRestorePassword=null;
        if(result!=RESULT_OK||data==null||data.getData()==null){
            if(password!=null)Arrays.fill(password,'\0');
            notifyBackupRestore("Backup restore cancelled. Your current records were not changed.",false);
            return;
        }
        if(password==null){
            notifyBackupRestore("Recovery password was cleared. Enter it again and choose the backup.",false);
            return;
        }
        if(!staff.signedIn()){
            Arrays.fill(password,'\0');
            notifyBackupRestore("Log in again before restoring a backup. Your current records were not changed.",false);
            return;
        }
        if(restoreInProgress){
            Arrays.fill(password,'\0');
            notifyBackupRestore("Another restore is already running.",false);
            return;
        }
        restoreInProgress=true;
        Uri selected=data.getData();
        String actor=staff.identity();
        new Thread(()->{
            File temporary=null;
            String message;
            boolean success=false;
            try{
                temporary=File.createTempFile("smart-prayer-restore-",".spab",getCacheDir());
                long copied=0;
                try(InputStream input=getContentResolver().openInputStream(selected);
                    OutputStream output=new FileOutputStream(temporary)){
                    if(input==null)throw new IOException("Android could not open the selected backup file.");
                    byte[] buffer=new byte[32768];
                    int count;
                    while((count=input.read(buffer))!=-1){
                        copied+=count;
                        if(copied>64L*1024L*1024L)throw new IOException("Backup file is larger than the 64 MB safety limit.");
                        output.write(buffer,0,count);
                    }
                    output.flush();
                }
                BackupArchive.RestoreResult restored=BackupArchive.restore(temporary,store.getWritableDatabase(),password,actor);
                message=restored.summary()+" Fingerprint templates and passwords were not restored.";
                success=true;
            }catch(Exception e){
                message="Restore failed; no partial database changes were kept. "+(e.getMessage()==null?"Check the selected file and recovery password.":e.getMessage());
            }finally{
                Arrays.fill(password,'\0');
                if(temporary!=null)temporary.delete();
                restoreInProgress=false;
            }
            final String notice=message;
            final boolean completed=success;
            runOnUiThread(()->notifyBackupRestore(notice,completed));
        }).start();
    }

    private void notifyBackupRestore(String message,boolean success){
        runOnUiThread(()->{
            if(!isDestroyed()&&web!=null)
                web.evaluateJavascript("window.onBackupRestoreComplete && window.onBackupRestoreComplete("+JSONObject.quote(message)+","+success+")",null);
            else if(!isDestroyed())toast(message);
        });
    }

    private void clearPendingRestorePassword(){
        if(pendingRestorePassword!=null){Arrays.fill(pendingRestorePassword,'\0');pendingRestorePassword=null;}
    }

    private void pickAttendance(){
        if(!staff.signedIn())return;
        Intent i=new Intent(Intent.ACTION_CREATE_DOCUMENT);i.addCategory(Intent.CATEGORY_OPENABLE);i.setType("text/csv");
        i.putExtra(Intent.EXTRA_TITLE,"Prayer_Attendance_"+exportFrom+"_"+exportTo+".csv");
        try{choosingDocument=true;startActivityForResult(i,EXPORT_ATTENDANCE);}catch(android.content.ActivityNotFoundException e){choosingDocument=false;toast("No document picker available.");}
    }
    private void pick(boolean export){
        if(!staff.signedIn())return;
        if(!export){try{staff.requireAdminAccess();}catch(Exception e){toast(e.getMessage());return;}}
        Intent i=new Intent(export?Intent.ACTION_CREATE_DOCUMENT:Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);i.setType(export?"text/csv":"*/*");
        if(export)i.putExtra(Intent.EXTRA_TITLE,"Prayer_Students.csv");
        try{choosingDocument=true;startActivityForResult(i,export?EXPORT:IMPORT);}
        catch(android.content.ActivityNotFoundException e){choosingDocument=false;toast("No document picker available.");}
    }
    private void pickRepair(){
        if(!staff.signedIn())return;
        try{staff.requireAdminAccess();}catch(Exception e){toast(e.getMessage());return;}
        Intent i=new Intent(Intent.ACTION_OPEN_DOCUMENT);
        // Android document providers label CSV inconsistently; allow all files
        // and validate the selected file's CSV content after selection.
        i.addCategory(Intent.CATEGORY_OPENABLE);i.setType("*/*");
        try{choosingDocument=true;startActivityForResult(i,REPAIR);}
        catch(android.content.ActivityNotFoundException e){choosingDocument=false;toast("No document picker available.");}
    }

    // Repair only the class/group field. Admission numbers, names, active flags,
    // enrollment dates and assigned fingerprint numbers are deliberately untouched.
    private int repairClassNames(java.util.List<JSONObject> rows) throws JSONException {
        staff.requireAdminAccess();
        SQLiteDatabase db=store.getWritableDatabase();
        java.util.HashSet<String> seen=new java.util.HashSet<>();
        db.beginTransaction();
        try{
            for(JSONObject row:rows){
                String admission=row.getString("admission").trim();
                String group=row.getString("group_name").trim();
                if(admission.isEmpty()||group.isEmpty()||group.indexOf('?')>=0)
                    throw new IllegalArgumentException("The CSV has a missing admission/class value or damaged '?' characters. No changes were saved.");
                if(!seen.add(admission.toLowerCase(java.util.Locale.ROOT)))
                    throw new IllegalArgumentException("Duplicate admission number in the repair CSV: "+admission+". No changes were saved.");
                ContentValues values=new ContentValues();
                values.put("group_name",group);
                if(db.update("students",values,"admission=?",new String[]{admission})!=1)
                    throw new IllegalArgumentException("Admission number "+admission+" was not found on this phone. No class names were changed.");
            }
            db.setTransactionSuccessful();
            return rows.size();
        }finally{db.endTransaction();}
    }
    @Override protected void onActivityResult(int request,int result,Intent data){
        super.onActivityResult(request,result,data);
        if(drive!=null && drive.handleActivityResult(request,result,data))return;
        if(request==RESTORE_BACKUP){handleBackupRestoreResult(result,data);return;}
        choosingDocument=false;
        if(!staff.signedIn()||result!=RESULT_OK||data==null||data.getData()==null)return;
        Uri uri=data.getData();
        String actor=staff.identity();
        new Thread(()->{
            String msg;
            try{
                if(request==EXPORT_ATTENDANCE){
                    JSONObject dates=new JSONObject().put("from",exportFrom).put("to",exportTo).put("limit",20000);
                    JSONArray dataRows=attendance.attendance(dates);
                    try(OutputStream out=getContentResolver().openOutputStream(uri,"wt")){
                        out.write(AttendanceStore.csv(dataRows).getBytes(StandardCharsets.UTF_8));
                    }
                    msg=dataRows.length()+" attendance records exported.";
                }else if(request==EXPORT){
                    try(OutputStream out=getContentResolver().openOutputStream(uri,"wt")){
                        out.write(Csv.encode(roster()).getBytes(StandardCharsets.UTF_8));
                    }
                    msg="Student register exported.";
                }else{
                    byte[] buffer=new byte[8192];ByteArrayOutputStream bytes=new ByteArrayOutputStream();
                    try(InputStream in=getContentResolver().openInputStream(uri)){int n;while((n=in.read(buffer))!=-1){if(bytes.size()+n>2000000)throw new IOException("File exceeds 2 MB.");bytes.write(buffer,0,n);}}
                    java.util.List<JSONObject> rows=Csv.read(Csv.decode(bytes.toByteArray()));
                    if(request==REPAIR){
                        int repaired=repairClassNames(rows);
                        msg=repaired+" student class names repaired. Student names, admission numbers and fingerprint assignments were not changed.";
                    }else{
                        SQLiteDatabase db=store.getWritableDatabase();db.beginTransaction();
                        try{for(JSONObject row:rows)save(row,actor);db.setTransactionSuccessful();}finally{db.endTransaction();}
                        msg=rows.size()+" students imported.";
                    }
                }
            }catch(Exception e){
                if(request==REPAIR)msg=e.getMessage()==null?"Class repair failed. No class names were changed.":e.getMessage();
                else msg=request==IMPORT?"Import failed. Check the CSV header, dates and duplicate admission numbers. No students imported.":"Export failed. Choose another file.";
            }
            String notice=msg;runOnUiThread(()->{if(!isDestroyed()){toast(notice);if(staff.signedIn())web.evaluateJavascript("window.refreshRoster && window.refreshRoster()",null);}});
        }).start();
    }
}
