import os, sqlite3, subprocess, tempfile, getpass, hashlib, hmac, secrets, json, uuid, time
from pathlib import Path
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
ROOT=Path(__file__).resolve().parent
STATE=ROOT/'health_state'; STATE.mkdir(mode=0o700,exist_ok=True)
keyfile=STATE/'key'; db=sqlite3.connect(STATE/'records.db')
db.executescript('''CREATE TABLE IF NOT EXISTS users(name TEXT PRIMARY KEY, salt BLOB, digest BLOB, role TEXT); CREATE TABLE IF NOT EXISTS patients(id TEXT PRIMARY KEY); CREATE TABLE IF NOT EXISTS grants(user TEXT, patient TEXT, PRIMARY KEY(user,patient)); CREATE TABLE IF NOT EXISTS records(id TEXT PRIMARY KEY, patient TEXT, filename TEXT, priority INTEGER, kind TEXT, details TEXT); CREATE TABLE IF NOT EXISTS audit(ts TEXT DEFAULT CURRENT_TIMESTAMP, user TEXT, action TEXT, detail TEXT);''')
if not keyfile.exists():
    if db.execute('SELECT count(*) FROM records').fetchone()[0]: raise RuntimeError('Encryption key missing; restore backup')
    with os.fdopen(os.open(keyfile,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600),'wb') as f: f.write(AESGCM.generate_key(bit_length=256))
aes=AESGCM(keyfile.read_bytes())
def digest(p,s): return hashlib.pbkdf2_hmac('sha256',p.encode(),s,600000)
def adduser(name,role):
    p=getpass.getpass('New password (12+ characters): ')
    if len(p)<12: raise ValueError('Password too short')
    s=secrets.token_bytes(16); db.execute('INSERT INTO users VALUES(?,?,?,?)',(name,s,digest(p,s),role)); db.commit()
def audit(action,detail=''):
    db.execute('INSERT INTO audit(user,action,detail) VALUES(?,?,?)',(user,action,detail)); db.commit()
def allowed(patient): return role=='admin' or db.execute('SELECT 1 FROM grants WHERE user=? AND patient=?',(user,patient)).fetchone() is not None
def require(patient):
    if not allowed(patient): audit('DENIED',patient); raise PermissionError('Patient access denied')
def admin():
    if role!='admin': audit('DENIED','admin action'); raise PermissionError('Admin only')
def engine(*args):
    r=subprocess.run([str(ROOT/'build/dfss'),*map(str,args)],capture_output=True,text=True,timeout=120)
    if r.returncode: raise RuntimeError(r.stderr.strip() or r.stdout.strip())
    return r.stdout.strip()
def upload():
    if role not in ('admin','doctor'): raise PermissionError('Upload denied')
    patient=input('Patient ID: ').strip(); require(patient)
    if not db.execute('SELECT 1 FROM patients WHERE id=?',(patient,)).fetchone(): raise ValueError('Unknown patient')
    path=Path(input('File path (without shell quotes): ').strip()).expanduser(); pri=int(input('Priority (1 routine, 2 diagnostic, 3 emergency): '))
    if pri not in (1,2,3): raise ValueError('Invalid priority')
    rid=uuid.uuid4().hex; kind='document'; details={}
    if path.suffix.lower()=='.dcm':
        import pydicom
        d=pydicom.dcmread(path,stop_before_pixels=True); kind='dicom'; details={k:str(getattr(d,k,'')) for k in ('Modality','StudyInstanceUID','SOPInstanceUID')}
    nonce=os.urandom(12); payload=nonce+aes.encrypt(nonce,path.read_bytes(),rid.encode())
    with tempfile.TemporaryDirectory() as t:
        p=Path(t)/'encrypted'; p.write_bytes(payload); print(engine('upload',9000,rid,p,pri))
    db.execute('INSERT INTO records VALUES(?,?,?,?,?,?)',(rid,patient,path.name,pri,kind,json.dumps(details))); db.commit(); audit('UPLOAD',rid); print('Record ID:',rid)
def record():
    rid=input('Record ID: ').strip(); r=db.execute('SELECT * FROM records WHERE id=?',(rid,)).fetchone()
    if not r: raise ValueError('Unknown record')
    require(r[1]); return r
def download():
    r=record(); dest=Path(input('Output path: ').strip()).expanduser()
    with tempfile.TemporaryDirectory() as t:
        p=Path(t)/'encrypted'; engine('download',9000,r[0],p); b=p.read_bytes(); plain=aes.decrypt(b[:12],b[12:],r[0].encode())
    with dest.open('xb') as f: f.write(plain)
    audit('DOWNLOAD',r[0]); print('Authenticated decryption successful')
def fhir():
    r=record(); print(json.dumps({'resourceType':'DocumentReference','id':r[0],'status':'current','subject':{'reference':'Patient/'+r[1]},'content':[{'attachment':{'title':r[2]}}]},indent=2)); audit('FHIR_EXPORT',r[0])
def main():
    global user,role
    if not db.execute('SELECT 1 FROM users').fetchone(): print('First run: create administrator'); adduser('admin','admin')
    user=input('Username: ').strip(); p=getpass.getpass('Password: '); r=db.execute('SELECT salt,digest,role FROM users WHERE name=?',(user,)).fetchone()
    if not r or not hmac.compare_digest(digest(p,r[0]),r[1]): audit('LOGIN_FAILED'); print('Invalid credentials'); return
    role=r[2]; audit('LOGIN'); expiry=time.monotonic()+900
    while time.monotonic()<expiry:
        print('\nDFSS Healthcare |',user,role,'\n1 Register patient  2 Add user  3 Grant patient access\n4 Upload  5 Download  6 List records  7 Cluster status\n8 Audit  9 FHIR export  0 Exit')
        c=input('Choice: ').strip()
        if time.monotonic()>=expiry: break
        try:
            if c=='0': break
            if c=='1':
                admin(); pid=input('Synthetic patient ID: ').strip();
                if not pid or not all(x.isalnum() or x=='-' for x in pid): raise ValueError('Invalid ID')
                db.execute('INSERT INTO patients VALUES(?)',(pid,)); db.commit(); audit('PATIENT_ADD',pid)
            elif c=='2':
                admin(); n=input('Username: ').strip(); rr=input('Role (admin/doctor/viewer): ').strip();
                if rr not in ('admin','doctor','viewer'): raise ValueError('Invalid role')
                adduser(n,rr); audit('USER_ADD',n)
            elif c=='3':
                admin(); n=input('Username: '); pid=input('Patient ID: ')
                if not db.execute('SELECT 1 FROM users WHERE name=?',(n,)).fetchone() or not db.execute('SELECT 1 FROM patients WHERE id=?',(pid,)).fetchone(): raise ValueError('Unknown user or patient')
                db.execute('INSERT OR IGNORE INTO grants VALUES(?,?)',(n,pid)); db.commit(); audit('GRANT',n+':'+pid)
            elif c=='4': upload()
            elif c=='5': download()
            elif c=='6':
                for r in db.execute('SELECT * FROM records'):
                    if allowed(r[1]): print(*r)
                audit('LIST')
            elif c=='7': print(engine('status',9000)); print(engine('policy',9000))
            elif c=='8':
                admin()
                for r in db.execute('SELECT * FROM audit ORDER BY rowid DESC LIMIT 50'): print(*r)
            elif c=='9': fhir()
            else: print('Invalid choice')
        except Exception as e: print('Error:',e); audit('ERROR',type(e).__name__)
    audit('LOGOUT')
if __name__=='__main__': main()
