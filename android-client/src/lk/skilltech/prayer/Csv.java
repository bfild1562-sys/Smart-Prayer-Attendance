package lk.skilltech.prayer;

import java.util.*;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.time.LocalDate;
import java.time.ZoneId;
import org.json.*;

final class Csv {
    // Decode common Android/Excel CSV encodings without silently replacing Arabic characters.
    static String decode(byte[] bytes) throws CharacterCodingException {
        if(bytes.length>=3 && (bytes[0]&255)==0xEF && (bytes[1]&255)==0xBB && (bytes[2]&255)==0xBF)
            return new String(bytes,3,bytes.length-3,StandardCharsets.UTF_8);
        if(bytes.length>=2 && (bytes[0]&255)==0xFF && (bytes[1]&255)==0xFE)
            return new String(bytes,2,bytes.length-2,StandardCharsets.UTF_16LE);
        if(bytes.length>=2 && (bytes[0]&255)==0xFE && (bytes[1]&255)==0xFF)
            return new String(bytes,2,bytes.length-2,StandardCharsets.UTF_16BE);
        try {
            return StandardCharsets.UTF_8.newDecoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
                .decode(ByteBuffer.wrap(bytes)).toString();
        } catch(CharacterCodingException invalidUtf8) {
            // Legacy Windows Arabic CSV commonly uses code page 1256.
            return new String(bytes, Charset.forName("windows-1256"));
        }
    }

    static final List<String> HEADER=Arrays.asList("admission","name","group_name","enrolled","active");

    static String encode(JSONArray rows)throws JSONException{
        StringBuilder out=new StringBuilder("\ufeffadmission,name,group_name,enrolled,active\r\n");
        for(int i=0;i<rows.length();i++){
            JSONObject record=rows.getJSONObject(i);
            for(int k=0;k<HEADER.size();k++){
                if(k>0)out.append(',');
                String s=k==4?(record.getBoolean("active")?"1":"0"):record.getString(HEADER.get(k));
                if(!s.isEmpty() && ("=+-@\t\r'".indexOf(s.charAt(0))>=0))s="'"+s;
                out.append('"').append(s.replace("\"","\"\"")).append('"');
            }
            out.append("\r\n");
        }
        return out.toString();
    }

    private static String normalizeHeader(String value){
        return value.trim().toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]","");
    }

    static List<JSONObject> read(String input)throws JSONException{
        if(input.startsWith("\ufeff"))input=input.substring(1);
        List<List<String>> rows=new ArrayList<>();
        List<String> row=new ArrayList<>();
        StringBuilder cell=new StringBuilder();
        boolean quoted=false,closed=false;
        for(int i=0;i<input.length();i++){
            char c=input.charAt(i);
            if(quoted){
                if(c=='"'){
                    if(i+1<input.length()&&input.charAt(i+1)=='"'){cell.append('"');i++;}
                    else{quoted=false;closed=true;}
                }else cell.append(c);
            }else if(c==','){row.add(cell.toString());cell.setLength(0);closed=false;}
            else if(c=='\r'||c=='\n'){
                if(c=='\r'&&i+1<input.length()&&input.charAt(i+1)=='\n')i++;
                row.add(cell.toString());rows.add(row);row=new ArrayList<>();cell.setLength(0);closed=false;
                if(rows.size()>5001)throw new IllegalArgumentException("CSV has too many rows.");
            }else if(c=='"' && cell.length()==0&&!closed){quoted=true;}
            else if(closed||c=='"'){throw new IllegalArgumentException("Malformed CSV quoting.");}
            else cell.append(c);
        }
        if(quoted)throw new IllegalArgumentException("Unclosed quoted CSV field.");
        if(!row.isEmpty()||cell.length()>0||closed){row.add(cell.toString());rows.add(row);}
        if(rows.isEmpty())throw new IllegalArgumentException("CSV is empty.");

        List<String> header=rows.get(0);
        Map<String,Integer> columns=new HashMap<>();
        for(int i=0;i<header.size();i++){
            String key=normalizeHeader(header.get(i));
            String canonical=null;
            if(Arrays.asList("admission","admissionnumber","indexnumber","indexno").contains(key))canonical="admission";
            else if(Arrays.asList("name","studentname","studentnameenglish","fullname").contains(key))canonical="name";
            else if(Arrays.asList("class","classname","group","groupname").contains(key))canonical="group_name";
            else if(Arrays.asList("enrolled","enrollmentdate").contains(key))canonical="enrolled";
            else if(Arrays.asList("active","status").contains(key))canonical="active";
            if(canonical!=null){
                if(columns.put(canonical,i)!=null)throw new IllegalArgumentException("Duplicate CSV column: "+header.get(i));
            }
        }
        if(!columns.containsKey("admission")||!columns.containsKey("name")||!columns.containsKey("group_name"))
            throw new IllegalArgumentException("CSV must contain Student Name (English), Class and Index Number columns (or admission,name,group_name).");

        String defaultDate=LocalDate.now(ZoneId.of("Asia/Colombo")).toString();
        List<JSONObject> out=new ArrayList<>();
        for(List<String> values:rows.subList(1,rows.size())){
            if(values.size()==1&&values.get(0).trim().isEmpty())continue;
            if(values.size()!=header.size())throw new IllegalArgumentException("CSV row has a different number of columns.");
            JSONObject obj=new JSONObject();
            for(String key:Arrays.asList("admission","name","group_name")){
                String value=values.get(columns.get(key)).trim();
                if(value.isEmpty())throw new IllegalArgumentException("Missing "+key+" in CSV.");
                if(key.equals("group_name") && value.indexOf('?')>=0)
                    throw new IllegalArgumentException("The Class column contains '?'. The source CSV may already have lost its Arabic characters. Export the original sheet as CSV UTF-8 and try again.");
                obj.put(key,value);
            }
            String enrolled=columns.containsKey("enrolled")?values.get(columns.get("enrolled")).trim():defaultDate;
            obj.put("enrolled",enrolled.isEmpty()?defaultDate:enrolled);
            String active=columns.containsKey("active")?values.get(columns.get("active")).trim().toLowerCase(Locale.ROOT):"1";
            if(active.isEmpty())active="1";
            if(Arrays.asList("1","true","active").contains(active))obj.put("active",true);
            else if(Arrays.asList("0","false","inactive").contains(active))obj.put("active",false);
            else throw new IllegalArgumentException("Invalid active/status value in CSV.");
            out.add(obj);
        }
        if(out.isEmpty())throw new IllegalArgumentException("CSV contains no student records.");
        return out;
    }
}
