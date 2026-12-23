using System;using System.Linq;using System.Collections.Generic;using Mono.Cecil;using Mono.Cecil.Cil;
// Use: mcs prejit_list.cs -r:Mono.Cecil.dll && mono prejit_list.exe Assembly-CSharp.dll <Managed folder> > Assembly-CSharp.prejit
// Lists the MethodDef rows that can be compiled ahead without making Mono run a static constructor.
class P{
 static Dictionary<TypeDefinition,bool> cc=new Dictionary<TypeDefinition,bool>();
 static Dictionary<MethodDefinition,bool> memo=new Dictionary<MethodDefinition,bool>();
 static bool TypeDirty(TypeReference t){
  if(t==null||t is GenericParameter)return false;
  var g=t as GenericInstanceType; if(g!=null&&g.GenericArguments.Any(TypeDirty))return true;
  var s=t as TypeSpecification; if(s!=null)return TypeDirty(s.ElementType);
  TypeDefinition d; try{d=t.Resolve();}catch{return true;}
  if(d==null)return true;
  bool v; if(cc.TryGetValue(d,out v))return v;
  v=d.Methods.Any(m=>m.IsConstructor&&m.IsStatic); return cc[d]=v;
 }
 static bool Dirty(MethodDefinition m,int depth){
  if(!m.HasBody)return false;
  foreach(var i in m.Body.Instructions){
   var f=i.Operand as FieldReference; if(f!=null&&(i.OpCode==OpCodes.Ldsfld||i.OpCode==OpCodes.Ldsflda||i.OpCode==OpCodes.Stsfld||i.OpCode==OpCodes.Ldtoken)&&TypeDirty(f.DeclaringType))return true;
   var r=i.Operand as MethodReference; if(r!=null){
    var a=r.DeclaringType as ArrayType; if(a!=null)continue;
    MethodDefinition d; try{d=r.Resolve();}catch{return true;}
    if(d==null)return true;
    // Mono puts small callees into the caller, with what they touch; bigger ones are called and compiled on their own
    if(d.HasBody&&d.Body.CodeSize<=64){
     if(TypeDirty(r.DeclaringType))return true;
     var gm=r as GenericInstanceMethod; if(gm!=null&&gm.GenericArguments.Any(TypeDirty))return true; if(depth>=4)return true; bool v; if(!memo.TryGetValue(d,out v)){memo[d]=false;v=Dirty(d,depth+1);memo[d]=v;} if(v)return true; }
   }
  }
  return false;
 }
 static IEnumerable<TypeDefinition> All(IEnumerable<TypeDefinition> t){foreach(var x in t){yield return x;foreach(var y in All(x.NestedTypes))yield return y;}}
 static void Main(string[] a){
  var res=new DefaultAssemblyResolver();res.AddSearchDirectory(a[1]);
  var mod=ModuleDefinition.ReadModule(a[0],new ReaderParameters{AssemblyResolver=res});
  var rows=new List<uint>();int total=0;
  foreach(var t in All(mod.Types))foreach(var m in t.Methods){total++;
   if(!m.HasBody||m.HasGenericParameters||TypeDirty(t))continue;
   bool gen=false;for(var x=t;x!=null;x=x.DeclaringType)gen|=x.HasGenericParameters; if(gen)continue;
   try{if(!Dirty(m,0))rows.Add(m.MetadataToken.RID);}catch{}
  }
  rows.Sort();
  Console.WriteLine("# prejit list v1\n# made for one build of the DLL\nsize "+new System.IO.FileInfo(a[0]).Length+"\nrows "+total);
  foreach(var r in rows)Console.WriteLine(r);
  Console.Error.WriteLine(rows.Count+" of "+total);
 }}
