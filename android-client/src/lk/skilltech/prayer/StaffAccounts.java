package lk.skilltech.prayer;

import android.content.SharedPreferences;
import android.database.Cursor;
import android.database.sqlite.SQLiteDatabase;
import android.util.Base64;
import java.security.MessageDigest;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Locale;
import java.util.UUID;
import org.json.*;

final class StaffAccounts {
    private static final String SHARED_SALT="U01BUlRQUkFZRVItTE9DQUw=";
    private static final String SHARED_DIGEST="RXSPr0J06BLB7Zr3T/nOwbI22/FikLHVeP1rJO/tkBE=";
    private final SQLiteDatabase db;
    private final SharedPreferences prefs;
    private volatile String current="";
    static void schema(SQLiteDatabase db){
        db.execSQL("CREATE TABLE staff(id TEXT PRIMARY KEY, username TEXT NOT NULL, normalized TEXT UNIQUE NOT NULL, salt TEXT NOT NULL, digest TEXT NOT NULL, admin INTEGER NOT NULL, approved INTEGER NOT NULL)");
        db.execSQL("CREATE TABLE staff_activity(id INTEGER PRIMARY KEY, staff_id TEXT NOT NULL REFERENCES staff(id), action TEXT NOT NULL, subject TEXT NOT NULL, at INTEGER NOT NULL)");
    }
    static void invitationSchema(SQLiteDatabase db){
        db.execSQL("CREATE TABLE IF NOT EXISTS staff_invitations(id TEXT PRIMARY KEY, code_hash TEXT NOT NULL UNIQUE, role TEXT NOT NULL, created_at INTEGER NOT NULL, expires_at INTEGER NOT NULL, used_by TEXT, revoked INTEGER NOT NULL DEFAULT 0)");
    }
    private static String tokenHash(String code) throws Exception{
        byte[] hash=MessageDigest.getInstance("SHA-256").digest(code.trim().getBytes(StandardCharsets.UTF_8));
        return enc(hash);
    }
    private static final String PREF_SHARED_SALT="staffSharedSalt";
    private static final String PREF_SHARED_DIGEST="staffSharedDigest";

    StaffAccounts(SQLiteDatabase db,SharedPreferences prefs){
        this.db=db;this.prefs=prefs;
        // Migrate accounts created by earlier app builds. New installations
        // choose their own shared password during first staff registration.
        if((!prefs.contains(PREF_SHARED_SALT)||!prefs.contains(PREF_SHARED_DIGEST))&&!first()){
            prefs.edit().putString(PREF_SHARED_SALT,SHARED_SALT)
                        .putString(PREF_SHARED_DIGEST,SHARED_DIGEST).commit();
        }
        String saved=prefs.getString("rememberStaff","");
        try(Cursor c=db.rawQuery("SELECT id FROM staff WHERE id=? AND approved=1 AND archived=0",new String[]{saved})){
            if(c.moveToFirst())current=c.getString(0);
        }
    }
    boolean signedIn(){return !current.isEmpty();}
    String identity(){String id=current;if(id.isEmpty())throw new IllegalStateException("Log in first.");return id;}
    boolean remembered(){return signedIn()&&current.equals(prefs.getString("rememberStaff",""));}
    boolean first(){try(Cursor c=db.rawQuery("SELECT 1 FROM staff WHERE archived=0 LIMIT 1",null)){return !c.moveToFirst();}}
    boolean legacy(){return first()&&prefs.contains("hash");}
    void logout(){prefs.edit().remove("rememberStaff").commit();current="";}
    JSONObject state()throws JSONException{
        JSONObject obj=new JSONObject().put("unlocked",signedIn()).put("first",first()).put("legacy",legacy()).put("server",prefs.getString("server",""));
        if(signedIn())try(Cursor c=db.rawQuery("SELECT username,admin FROM staff WHERE id=?",new String[]{identity()})){
            if(c.moveToFirst())obj.put("username",c.getString(0)).put("admin",c.getInt(1)==1);
        }
        return obj;
    }
    private void checkRetry(){if(System.currentTimeMillis()<prefs.getLong("retry",0))throw new IllegalArgumentException("Try again in one minute.");}
    private void incorrect(){
        int fails=prefs.getInt("fails",0)+1;
        prefs.edit().putInt("fails",fails%5).putLong("retry",fails%5==0?System.currentTimeMillis()+60000:0).commit();
        throw new IllegalArgumentException("Check your username and password.");
    }
    private static String enc(byte[] bytes){return Base64.encodeToString(bytes,Base64.NO_WRAP);}
    private static boolean matches(String pass,String salt,String digest)throws Exception{
        return MessageDigest.isEqual(MainActivity.hash(pass,Base64.decode(salt,0)),Base64.decode(digest,0));
    }
    private boolean matchesSharedPassword(String pass)throws Exception{
        String salt=prefs.getString(PREF_SHARED_SALT,null);
        String digest=prefs.getString(PREF_SHARED_DIGEST,null);
        return salt!=null&&digest!=null&&matches(pass,salt,digest);
    }
    String signup(JSONObject d)throws Exception{
        String name=d.getString("username").trim();
        if(name.length()<1||name.length()>60||name.matches(".*[\\p{Cntrl}].*"))
            throw new IllegalArgumentException("Enter a username of 1–60 characters.");
        String pass=d.getString("password");
        if(pass.length()<8||pass.length()>128)
            throw new IllegalArgumentException("Use a shared staff password of 8–128 characters.");
        if(!pass.equals(d.getString("confirm")))throw new IllegalArgumentException("Passwords do not match.");

        boolean firstAccount=first();
        String salt;
        String digest;
        if(firstAccount){
            byte[] saltBytes=new byte[16];
            new SecureRandom().nextBytes(saltBytes);
            salt=enc(saltBytes);
            digest=enc(MainActivity.hash(pass,saltBytes));
        }else{
            salt=prefs.getString(PREF_SHARED_SALT,null);
            digest=prefs.getString(PREF_SHARED_DIGEST,null);
            if(salt==null||digest==null)
                throw new IllegalStateException("Shared staff password is not configured. Reopen the app to complete first-time setup.");
            if(!matches(pass,salt,digest))
                throw new IllegalArgumentException("Enter the shared institution password chosen by the first staff member.");
        }

        String key=UUID.randomUUID().toString();
        db.beginTransaction();
        try{
            db.execSQL("INSERT INTO staff(id,username,normalized,salt,digest,admin,approved) VALUES(?,?,?,?,?,?,?)",
                new Object[]{key,name,name.toLowerCase(Locale.ROOT),salt,digest,1,1});
            if(firstAccount&&!prefs.edit().putString(PREF_SHARED_SALT,salt)
                                          .putString(PREF_SHARED_DIGEST,digest).commit()){
                db.delete("staff","id=?",new String[]{key});
                throw new IllegalStateException("Could not save the shared institution password on this phone. Try again.");
            }
            db.setTransactionSuccessful();
        }catch(android.database.sqlite.SQLiteConstraintException e){
            throw new IllegalArgumentException("That username is already registered.");
        }finally{
            db.endTransaction();
        }
        return firstAccount
            ? "First staff account created. This is now the shared institution password for all staff. Keep it safe."
            : "Staff account created. Use the shared institution password to log in.";
    }
    // TEST BUILD: local staff access is username-only. No password is requested
    // or checked. Unknown usernames are created as local administrators.
    void login(JSONObject d)throws Exception{
        String name=d.optString("username","").trim();
        if(name.length()<1||name.length()>60||name.matches(".*[\\p{Cntrl}].*"))
            throw new IllegalArgumentException("Enter a username of 1–60 characters.");
        String normalized=name.toLowerCase(Locale.ROOT);
        String id=null;
        try(Cursor c=db.rawQuery("SELECT id FROM staff WHERE normalized=?",new String[]{normalized})){
            if(c.moveToFirst())id=c.getString(0);
        }
        if(id==null){
            byte[] saltBytes=new byte[16];
            new SecureRandom().nextBytes(saltBytes);
            String salt=enc(saltBytes);
            String digest=enc(MainActivity.hash(UUID.randomUUID().toString(),saltBytes));
            id=UUID.randomUUID().toString();
            db.beginTransaction();
            try{
                db.execSQL("INSERT INTO staff(id,username,normalized,salt,digest,admin,approved,archived) VALUES(?,?,?,?,?,?,?,0)",
                    new Object[]{id,name,normalized,salt,digest,1,1});
                db.setTransactionSuccessful();
            }catch(android.database.sqlite.SQLiteConstraintException e){
                throw new IllegalArgumentException("That username is already registered. Try its exact spelling.");
            }finally{
                db.endTransaction();
            }
        }else{
            // Username-only test access also re-enables a previously disabled or archived local account.
            db.execSQL("UPDATE staff SET archived=0,approved=1 WHERE id=?",new Object[]{id});
        }
        prefs.edit().remove("retry").remove("fails").putString("rememberStaff",d.optBoolean("remember")?id:"").commit();
        current=id;
    }
    private void requireAdmin()throws JSONException{if(!state().optBoolean("admin"))throw new IllegalStateException("Administrator access required.");}
    void requireAdminAccess()throws JSONException{requireAdmin();}
    JSONArray pending()throws JSONException{
        requireAdmin();JSONArray out=new JSONArray();
        try(Cursor c=db.rawQuery("SELECT id,username FROM staff WHERE approved=0 AND archived=0 ORDER BY username",null)){while(c.moveToNext())out.put(new JSONObject().put("id",c.getString(0)).put("username",c.getString(1)));}
        return out;
    }
    void approve(String key)throws JSONException{
        requireAdmin();
        db.execSQL("UPDATE staff SET approved=1 WHERE id=? AND archived=0",new Object[]{key});
    }
    String generateInvite()throws Exception{
        requireAdmin();byte[] bytes=new byte[18];new SecureRandom().nextBytes(bytes);
        String code=Base64.encodeToString(bytes,Base64.URL_SAFE|Base64.NO_PADDING|Base64.NO_WRAP);
        String hash=tokenHash(code);
        db.execSQL("INSERT INTO staff_invitations(id,code_hash,role,created_at,expires_at,used_by,revoked) VALUES(?,?,?,?,?,NULL,0)",new Object[]{UUID.randomUUID().toString(),hash,"staff",System.currentTimeMillis(),System.currentTimeMillis()+7L*24*60*60*1000});
        record(identity(),"Created staff invitation","Expires in 7 days");
        return code;
    }
    JSONArray invitations()throws Exception{
        requireAdmin();JSONArray out=new JSONArray();
        try(Cursor c=db.rawQuery("SELECT id,created_at,expires_at,used_by,revoked FROM staff_invitations ORDER BY created_at DESC LIMIT 50",null)){
            while(c.moveToNext())out.put(new JSONObject().put("id",c.getString(0)).put("created",c.getLong(1)).put("expires",c.getLong(2)).put("used",!c.isNull(3)).put("revoked",c.getInt(4)==1));
        }return out;
    }
    void revokeInvite(String id)throws Exception{requireAdmin();db.execSQL("UPDATE staff_invitations SET revoked=1 WHERE id=? AND used_by IS NULL",new Object[]{id});record(identity(),"Revoked staff invitation",id);}
    JSONArray members()throws Exception{
        requireAdmin();JSONArray out=new JSONArray();
        try(Cursor c=db.rawQuery("SELECT id,username,admin,approved FROM staff WHERE archived=0 ORDER BY username COLLATE NOCASE",null)){
            while(c.moveToNext())out.put(new JSONObject().put("id",c.getString(0)).put("username",c.getString(1)).put("admin",c.getInt(2)==1).put("approved",c.getInt(3)==1));
        }return out;
    }
    void setAccess(String id,boolean active)throws Exception{
        requireAdmin();if(id.equals(identity()))throw new IllegalArgumentException("Cannot deactivate your own account.");
        db.execSQL("UPDATE staff SET approved=? WHERE id=? AND archived=0",new Object[]{active?1:0,id});record(identity(),active?"Enabled staff":"Disabled staff",id);
    }
    void record(String actor,String action,String subject){
        db.execSQL("INSERT INTO staff_activity(staff_id,action,subject,at) VALUES(?,?,?,?)",new Object[]{actor,action,subject,System.currentTimeMillis()});
    }
    JSONArray activity()throws JSONException{
        requireAdmin();JSONArray out=new JSONArray();
        try(Cursor c=db.rawQuery("SELECT s.username,a.action,a.subject,a.at FROM staff_activity a JOIN staff s ON s.id=a.staff_id ORDER BY a.id DESC LIMIT 100",null)){
            while(c.moveToNext())out.put(new JSONObject().put("username",c.getString(0)).put("action",c.getString(1)).put("subject",c.getString(2)).put("at",c.getLong(3)));
        }
        return out;
    }
}
