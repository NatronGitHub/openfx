
// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_PARAM_H
#define OFXH_PARAM_H

#include <string>
#include <map>
#include <list>
#include <vector>
#include <mutex>
#include <thread>
#include "ofxhMemory.h" // OFX::Host::auto_ptr (std::unique_ptr)
#include <cstdarg>

//ofx
#include "ofxParam.h"

//ofxh
#include "ofxhPropertySuite.h"

/** @brief HostSupport-private host descriptor property (int X 1, default 0): set it to 1 when
 the host's newParam() creates a Param::BytesInstance subclass for kOfxParamTypeBytes params.
 While it is 0, paramDefine() returns kOfxStatErrUnsupported for Bytes params (kOfxStatErrUnknown if
 the host removed the property, as an OFX 1.4 host that doesn't know the type). The OFX standard
 defines no host property for Bytes params: plug-ins find out from the paramDefine() status.
 */
#define kOfxHostSupportHostPropSupportsBytes "sf.openfx.net.OfxHostSupportHostPropSupportsBytes"


namespace OFX {

  namespace Host {

    namespace Param {

      /// fetch the param suite
      const void *GetSuite(int version);

      /// Per-thread storage of the value that getV() returns by pointer (the char* of the string,
      /// string-choice and custom params, the OfxBytes data of the bytes params): one slot per
      /// thread, per parameter instance.
      ///
      /// The spec lets several threads read a parameter at once: "a main and render thread may
      /// both simultaneously attempt to access a parameter from a single effect instance. The
      /// locking should ... not block on read/read access" (ofxThreadSafety.rst), and a value string
      /// returned by the host is valid "until the next OFX API function is called" (ofxCoreAPI.rst,
      /// "Strings"). One buffer per parameter would be written by two readers at once (#422).
      ///
      /// What HostSupport guarantees: the pointer that getV() gives a thread points into that
      /// thread's slot, which only that thread writes. It stays valid until the same thread's next
      /// getV() on the same parameter (or the parameter's destruction), whatever other threads read
      /// in the meantime. The lock is held only to find or add the slot, not while the value is
      /// fetched. A slot is kept for each thread that has read the parameter, until the parameter
      /// is destroyed, with its capacity (the largest value it held, e.g. of a bytes param); a
      /// thread id reused by a new thread reuses its slot.
      template <class T>
      class PerThreadValue {
      public:
        PerThreadValue() = default;
        PerThreadValue(const PerThreadValue &) = delete;
        PerThreadValue &operator=(const PerThreadValue &) = delete;

        /// the calling thread's slot (empty the first time)
        T &forThisThread()
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _values[std::this_thread::get_id()];
        }

      private:
        std::mutex _mutex;
        std::map<std::thread::id, T> _values; ///< (a std::map: adding a slot doesn't move the others)
      };

      bool isColourParam(const std::string &paramType);

      bool isIntParam(const std::string &paramType);

      /// is this a standard type
      bool isStandardType(const std::string &type);
      
      /// base class for all params
      class Base {
        static constexpr int kMagic = 0x0fa7a3e5; ///< magic number for param descriptors and instances
        const int _magic = kMagic; ///< to tell a param handle from another pointer (first: the smallest offset)

        Base();
      protected:
        std::string   _paramName;
        std::string   _paramType;
        Property::Set _properties;        
      public:
        Base(const std::string &name, const std::string &type);
        Base(const std::string &name, const std::string &type, const Property::Set &properties);
        virtual ~Base();

        /// grab a handle on the parameter for passing to the C API
        OfxParamHandle getHandle() const;

        /// is this a param descriptor or instance, or another pointer that a plug-in passed as a
        /// param handle? ("kOfxStatErrBadHandle - if the parameter handle was invalid",
        /// ofxParam.h). Not virtual: it is called on that pointer, before anything is known of it,
        /// as Property::Set::verifyMagic() (OFX_HOSTSUPPORT_NO_SANITIZE_VPTR, ofxhPropertySuite.h).
        /// A deleted param isn't detected.
        OFX_HOSTSUPPORT_NO_SANITIZE_VPTR bool verifyMagic() const { return _magic == kMagic; }

        /// grab a handle on the properties of this parameter for the C api
        OfxPropertySetHandle getPropHandle() const;

        const Property::Set &getProperties() const;

        Property::Set &getProperties();

        const std::string &getType() const;

        const std::string &getName() const;

        const std::string &getParentName() const;

        const std::string &getLabel() const;

        const std::string &getShortLabel() const;

        const std::string &getLongLabel() const;

        const std::string &getScriptName() const;

        const std::string &getDoubleType() const;

        const std::string &getDefaultCoordinateSystem() const;

        const std::string &getCacheInvalidation() const;

        const std::string &getHint() const;

#ifdef OFX_EXTENSIONS_NATRON
        // Is the hint string encoded in markdown instead of plain-text ?
        bool isHintInMarkdown() const;
#endif

        bool getEnabled() const;

        bool getCanUndo() const;

        bool getSecret() const;

        bool getIsPersistent() const;

        bool getEvaluateOnChange() const;

        bool getCanAnimate() const;
      };

      /// kOfxParamPropChoiceOrder of a Choice or StrChoice param descriptor or instance, as OFX 1.5.1
      /// (ofxParameter.rst, Setting Choice Param Order) says: "This property contains a set of
      /// integers, of the same length as the options for the choice parameter." "The default, if
      /// unspecified, is ordinal integers starting from zero, so the options are displayed in their
      /// natural order." "Values may be arbitrary 32-bit integers. The same value must not occur more
      /// than once in the order list; behavior is undefined if the same value occurs twice in the list."
      ///
      /// So the order has at least the options' length: it is completed with the missing indexes (an
      /// option appended gets its index), cut when the options shrink, and empty when they are reset.
      /// An order set longer than the options, e.g. before them, is kept. An entry that nobody set is
      /// its index; the values the plug-in (or the host) sets are kept, and HostSupport changes none of
      /// them. Fewer values than options (a partial order, or a reset of the order) are completed with
      /// the indexes of the others: {5, 1} for three options is {5, 1, 2}. A duplicate can result,
      /// which the spec makes undefined behaviour: from the plug-in's values (0 set on the third option
      /// while the first one is 0 by default), or from a cut followed by an append without an order
      /// ({2, 0, 1}, cut to 2 options, then an append, gives {2, 0, 2}), when a plug-in that uses an
      /// explicit order doesn't give one for the option it appends. An instance starts with its
      /// descriptor's values, and follows the same rule.
      class ChoiceOrderHook : public Property::NotifyHook {
        Property::Set &_props;
        int _nOptions;  ///< the number of options at the last change
        bool _syncing;  ///< (the hook is setting the order)
        void update(bool cut);
      public:
        explicit ChoiceOrderHook(Property::Set &props);
        // not copyable: it is a hook of _props
        ChoiceOrderHook(const ChoiceOrderHook &) = delete;
        ChoiceOrderHook &operator=(const ChoiceOrderHook &) = delete;
        /// add the hook to the options and the order (after the owner's hooks: a host sees the options
        /// change before their order)
        void listen();
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
      };

      /// the param descriptor or instance of a handle that a plug-in passed (an OfxParamHandle,
      /// Base::getHandle()), or NULL if the handle is NULL or not a param (its magic number): the
      /// suite functions then return kOfxStatErrBadHandle. As ImageEffect::effectBaseFromHandle().
      OFX_HOSTSUPPORT_NO_SANITIZE_VPTR
      inline Base *paramBaseFromHandle(OfxParamHandle handle)
      {
        Base *base = reinterpret_cast<Base *>(handle);
        return base && base->verifyMagic() ? base : NULL;
      }

      /// the Descriptor of a plugin parameter
      class Descriptor : public Base {
        Descriptor();

        /// Bytes params (OFX 1.5): kOfxParamPropDefault points to the plug-in's OfxBytes, whose data may be
        /// freed when describeInContext returns (e.g. a buffer on the stack), but each new instance reads
        /// the default (BytesInstance). The descriptor keeps a copy, made when the plug-in sets the
        /// property, and the property points to it.
        class BytesDefaultHook : public Property::NotifyHook {
          Descriptor &_descriptor;
          bool _copying;
        public:
          explicit BytesDefaultHook(Descriptor &descriptor) : _descriptor(descriptor), _copying(false) {}
          virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
        };
        std::vector<unsigned char> _bytesDefaultData;
        OfxBytes _bytesDefault;
        auto_ptr<BytesDefaultHook> _bytesDefaultHook;
        auto_ptr<ChoiceOrderHook> _choiceOrderHook; ///< Choice and StrChoice params
        /// the short and long labels follow the label; the display range follows the range of a
        /// numeric param (ofxParam.h, kOfxParamPropMin: "Setting this will also reset
        /// ::kOfxParamPropDisplayMin", and the same for the max)
        auto_ptr<Property::LinkedPropertiesHook> _linkedHook;
        // not copyable: the hook refers to this descriptor, and the default property points to _bytesDefault
        Descriptor(const Descriptor &);
        Descriptor &operator=(const Descriptor &);
       
      public:
        /// make a parameter, with the given type and name
        Descriptor(const std::string &type, const std::string &name);
        
        /// add standard param props, will call the below
        void addStandardParamProps(const std::string &type);

        /// add standard properties to a params that can take an interact
        void addInteractParamProps(const std::string &type);

        /// add standard properties to a value holding param
        void addValueParamProps(const std::string &type, Property::TypeEnum valueType, int dim);

        /// add standard properties to a value holding param
        void addNumericParamProps(const std::string &type, Property::TypeEnum valueType, int dim);
      };
      
      /// base class to the param set instance and param set descriptor
      class BaseSet {
        static constexpr int kMagic = 0x0fa7a5e7; ///< magic number for param set descriptors and instances
        const int _magic = kMagic; ///< to tell a param set handle from another pointer (first: the smallest offset)

      public:
        virtual ~BaseSet();

        /// obtain a handle on this set for passing to the C api
        OfxParamSetHandle getParamSetHandle() const;

        /// is this a param set, or another pointer that a plug-in passed as a param set handle?
        /// (ofxParam.h: "kOfxStatErrBadHandle - if the plugin handle was invalid" for paramDefine
        /// and paramGetHandle, "if the parameter handle was invalid" for paramSetGetPropertySet, "if
        /// the instance handle was invalid" for paramEditBegin and paramEditEnd). Not virtual: it
        /// is called on that pointer, before anything is known of it, as
        /// Property::Set::verifyMagic() (OFX_HOSTSUPPORT_NO_SANITIZE_VPTR, ofxhPropertySuite.h). A
        /// deleted set isn't detected.
        OFX_HOSTSUPPORT_NO_SANITIZE_VPTR bool verifyMagic() const { return _magic == kMagic; }

        /// get the property handle that lives with the set
        /// The plugin descriptor/instance that derives from
        /// this will provide this.
        virtual Property::Set &getParamSetProps() = 0;
      };

      /// the param set of a handle that a plug-in passed (an OfxParamSetHandle,
      /// BaseSet::getParamSetHandle()), or NULL if the handle is NULL or not a param set (its magic
      /// number): the suite functions then return kOfxStatErrBadHandle. As paramBaseFromHandle().
      OFX_HOSTSUPPORT_NO_SANITIZE_VPTR
      inline BaseSet *paramSetFromHandle(OfxParamSetHandle handle)
      {
        BaseSet *set = reinterpret_cast<BaseSet *>(handle);
        return set && set->verifyMagic() ? set : NULL;
      }

      /// a set of parameters
      class SetDescriptor : public BaseSet {
        std::map<std::string, Descriptor*> _paramMap;
        std::list<Descriptor *> _paramList;
        
        /// CC doesn't exist
        SetDescriptor(const SetDescriptor &);

      public:
        /// default ctor
        SetDescriptor();

        /// dtor
        virtual ~SetDescriptor();

        /// get the map of params
        const std::map<std::string, Descriptor*> &getParams() const;

        /// get the list of params
        const std::list<Descriptor *> &getParamList() const;

        /// define a param
        virtual Descriptor *paramDefine(const char *paramType,
                                        const char *name);

        /// add a param in
        virtual void addParam(const std::string &name, Descriptor *p);
      };

      // forward declare
      class SetInstance;

      /// the description of a plugin parameter
      class Instance : public Base, protected Property::NotifyHook {
        Instance();  
        /// as Descriptor::_linkedHook: the host's setLabel() for a new label sees the short and long
        /// labels it resets, and its setDisplayRange() is called after its setRange()
        auto_ptr<Property::LinkedPropertiesHook> _linkedHook;
      protected:
        SetInstance*  _paramSetInstance;
        Instance*     _parentInstance;
      public:
        virtual ~Instance();

        /// make a parameter, with the given type and name
        explicit Instance(Descriptor& descriptor, Param::SetInstance* instance = 0);

        //        OfxStatus instanceChangedAction(const std::string &why,
        //                                        OfxTime     time,
        //                                        double      renderScaleX,
        //                                        double      renderScaleY);

        // get the param instance
        OFX::Host::Param::SetInstance* getParamSetInstance() { return _paramSetInstance; }

        // set/get parent instance
        void setParentInstance(Instance* instance);
        Instance* getParentInstance();

        // copy one parameter to another, with a range (NULL means to copy all animation)
        virtual OfxStatus copyFrom(const Instance &instance, OfxTime offset, const OfxRangeD* range);

        // callback which should set enabled state as appropriate
        virtual void setEnabled();

        // callback which should set secret state as appropriate
        virtual void setSecret();

        /// callback which should update the labels: called when kOfxPropLabel, kOfxPropShortLabel or
        /// kOfxPropLongLabel is set. A new label also resets the short and long labels (ofxCore.h,
        /// kOfxPropLabel), so one plug-in write may call it up to three times; the last call sees
        /// the three new labels. It is also called for the host's own writes of the three labels,
        /// so an override must not write them (it would call itself)
        virtual void setLabel();

        /// callback which should update hint
        virtual void setHint();

        /// callback which should set default value
        virtual void setDefault();

        /// callback which should set range
        virtual void setRange();

        /// callback which should set display range
        virtual void setDisplayRange();

        /// callback which should set evaluate on change
        virtual void setEvaluateOnChange();

#ifdef OFX_EXTENSIONS_NATRON
        /// callback which should update the label on the viewport
        virtual void setInViewportLabel();

        /// callback which should set secret state in the viewport as appropriate
        virtual void setInViewportSecret();
#endif

        // va list calls below turn the var args (oh what a mistake)
        // suite functions into virtual function calls on instances
        // they are not to be overridden by host implementors by
        // by the various typeed param instances so that they can
        // deconstruct the var args lists

        /// get a value, implemented by instances to deconstruct var args
        virtual OfxStatus getV(va_list arg);

        /// get a value, implemented by instances to deconstruct var args
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// set a value, implemented by instances to deconstruct var args
        virtual OfxStatus setV(va_list arg);

        /// key a value, implemented by instances to deconstruct var args
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// derive a value, implemented by instances to deconstruct var args
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// integrate a value, implemented by instances to deconstruct var args
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);

        /// overridden from Property::NotifyHook
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
      };

      class KeyframeParam {
      public:
        virtual OfxStatus getNumKeys(unsigned int &nKeys) const ;
        virtual OfxStatus getKeyTime(int nth, OfxTime& time) const ;
        virtual OfxStatus getKeyIndex(OfxTime time, int direction, int & index) const ;
        virtual OfxStatus deleteKey(OfxTime time) ;
        virtual OfxStatus deleteAllKeys() ;

        virtual ~KeyframeParam() {
        }
      };

      class GroupInstance : public Instance {
      protected:
        std::vector<Param::Instance*> _children;
      public:
        GroupInstance(Descriptor& descriptor, Param::SetInstance* instance = 0);

        void setChildren(std::vector<Param::Instance*> children);
        const std::vector<Param::Instance*> &getChildren() const;

        /// callback which should update open state
        virtual void setOpen();

        /// overridden from Property::NotifyHook
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
      };

      class PageInstance : public Instance {
      public:
        PageInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}
        const std::map<int,Param::Instance*> &getChildren() const;
      protected :
        mutable std::map<int,Param::Instance*> _children; ///< a cache, filled by getChildren() const on its first call
      };

      class IntegerInstance : public Instance, public KeyframeParam {
      public:
        IntegerInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these 
        virtual OfxStatus get(int&) = 0;
        virtual OfxStatus get(OfxTime time, int&) = 0;
        virtual OfxStatus set(int) = 0;
        virtual OfxStatus set(OfxTime time, int) = 0;

        // probably derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, int&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, int&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class ChoiceInstance : public Instance, public KeyframeParam {
        ChoiceOrderHook _choiceOrder;
      public:
        ChoiceInstance(Descriptor& descriptor, Param::SetInstance* instance = 0);

        // callback which should set option as appropriate
        virtual void setOption(int num);

        // Deriving implementatation needs to overide these 
        virtual OfxStatus get(int&) = 0;
        virtual OfxStatus get(OfxTime time, int&) = 0;
        virtual OfxStatus set(int) = 0;
        virtual OfxStatus set(OfxTime time, int) = 0;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// overridden from Instance
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
      };

      class StrChoiceInstance : public Instance, public KeyframeParam {
        PerThreadValue<std::string> _returnValue; ///< what getV() returns, per thread (see PerThreadValue)
        ChoiceOrderHook _choiceOrder;
      public:
        StrChoiceInstance(Descriptor& descriptor, Param::SetInstance* instance = 0);

        /// the default enum value: kOfxParamPropDefault if set, else the first enum.
        /// "If no default value is set by the plugin, the host should use the first
        /// defined option (index 0)." (OFX 1.5, String-Valued Choice Parameters)
        std::string getDefaultEnum() const;

        /// whether v is one of the enums (kOfxParamPropChoiceEnum); any value is, without enums
        bool isEnum(const std::string &v) const;

        /// the value a host sets for v, a value it loads from a project or gets from its user:
        /// v if it is one of the enums, else the default (getDefaultEnum()), else the first enum.
        /// Then warning (if not null) gets the message the host should give, else it is cleared.
        /// See ofxhParam.cpp for the spec.
        std::string hostValue(const std::string &v, std::string *warning = nullptr) const;

        // callback which should set option as appropriate
        virtual void setOption(int num);

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(std::string &) = 0;
        virtual OfxStatus get(OfxTime time, std::string &) = 0;
        virtual OfxStatus set(const char*) = 0;
        virtual OfxStatus set(OfxTime time, const char*) = 0;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// overridden from Instance
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;
      };

      class DoubleInstance : public Instance, public KeyframeParam {
      public:
        DoubleInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these 
        virtual OfxStatus get(double&) = 0;
        virtual OfxStatus get(OfxTime time, double&) = 0;
        virtual OfxStatus set(double) = 0;
        virtual OfxStatus set(OfxTime time, double) = 0;
        virtual OfxStatus derive(OfxTime time, double&) = 0;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, double&) = 0;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class BooleanInstance : public Instance, public KeyframeParam {
      public:
        BooleanInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(bool&) = 0;
        virtual OfxStatus get(OfxTime time, bool&) = 0;
        virtual OfxStatus set(bool) = 0;
        virtual OfxStatus set(OfxTime time, bool) = 0;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);
      };

      class RGBAInstance : public Instance, public KeyframeParam {
      public:
        RGBAInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(double&,double&,double&,double&) = 0;
        virtual OfxStatus get(OfxTime time, double&,double&,double&,double&) = 0;
        virtual OfxStatus set(double,double,double,double) = 0;
        virtual OfxStatus set(OfxTime time, double,double,double,double) = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, double&,double&,double&,double&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&,double&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class RGBInstance : public Instance, public KeyframeParam {
      public:
        RGBInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(double&,double&,double&) = 0;
        virtual OfxStatus get(OfxTime time, double&,double&,double&) = 0;
        virtual OfxStatus set(double,double,double) = 0;
        virtual OfxStatus set(OfxTime time, double,double,double) = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, double&,double&,double&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };
        
      class Double2DInstance : public Instance, public KeyframeParam {
      public:
        Double2DInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(double&,double&) = 0;
        virtual OfxStatus get(OfxTime time, double&,double&) = 0;
        virtual OfxStatus set(double,double) = 0;
        virtual OfxStatus set(OfxTime time, double,double) = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, double&,double&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class Integer2DInstance : public Instance, public KeyframeParam {
      public:
        Integer2DInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(int&,int&) = 0;
        virtual OfxStatus get(OfxTime time, int&,int&) = 0;
        virtual OfxStatus set(int,int) = 0;
        virtual OfxStatus set(OfxTime time, int,int) = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, int&,int&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, int&,int&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class Double3DInstance : public Instance , public KeyframeParam{
      public:
        Double3DInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        // Deriving implementatation needs to overide these
        virtual OfxStatus get(double&,double&,double&)  = 0;
        virtual OfxStatus get(OfxTime time, double&,double&,double&)  = 0;
        virtual OfxStatus set(double,double,double)  = 0;
        virtual OfxStatus set(OfxTime time, double,double,double)  = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, double&,double&,double&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class Integer3DInstance : public Instance, public KeyframeParam {
      public:
        Integer3DInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        virtual OfxStatus get(int&,int&,int&) = 0;
        virtual OfxStatus get(OfxTime time, int&,int&,int&) = 0;
        virtual OfxStatus set(int,int,int) = 0;
        virtual OfxStatus set(OfxTime time, int,int,int) = 0;

        // derived class does not need to implement, default is an approximation
        virtual OfxStatus derive(OfxTime time, int&,int&,int&) ;
        virtual OfxStatus integrate(OfxTime time1, OfxTime time2, int&,int&,int&) ;

        /// implementation of var args function
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus deriveV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus integrateV(OfxTime time1, OfxTime time2, va_list arg);
      };

      class StringInstance : public Instance, public KeyframeParam {
        PerThreadValue<std::string> _returnValue; ///< what getV() returns, per thread (see PerThreadValue)
      public:
        StringInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}

        virtual OfxStatus get(std::string &) = 0;
        virtual OfxStatus get(OfxTime time, std::string &) = 0;
        virtual OfxStatus set(const char*) = 0;
        virtual OfxStatus set(OfxTime time, const char*) = 0;

        /// implementation of var args function. The char* points to this thread's PerThreadValue
        /// slot: valid until this thread's next getV() on this param (the spec: "until the next OFX
        /// API function is called", ofxCoreAPI.rst)
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function. The char* points to this thread's PerThreadValue
        /// slot: valid until this thread's next getV() on this param (the spec: "until the next OFX
        /// API function is called", ofxCoreAPI.rst)
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);
      };

      /// OFX 1.5 Bytes param (kOfxParamTypeBytes): an opaque block of plug-in data.
      ///
      /// The value is passed through the parameter suite as an OfxBytes struct:
      /// - paramGetValue(param, OfxBytes *bytes): the host fills *bytes. The data pointer
      ///   belongs to the host and, like strings, is only valid until the calling thread's next
      ///   paramGetValue on this param (it points to this thread's slot of storage owned by this
      ///   instance, see PerThreadValue);
      /// - paramSetValue(param, const OfxBytes *bytes): the host copies bytes->length bytes
      ///   from bytes->data. A NULL OfxBytes pointer, or a zero length, sets an empty value.
      /// The default (kOfxParamPropDefault) is "pointer to OfxBytes struct of one dimension,
      /// or nullptr". The pointed data belongs to the plug-in, so the default is copied
      /// when the instance is created: use getDefault().
      ///
      /// A host that implements this class must also set kOfxHostSupportHostPropSupportsBytes
      /// to 1 on its host descriptor, otherwise paramDefine() rejects Bytes params with
      /// kOfxStatErrUnsupported.
      class BytesInstance : public Instance, public KeyframeParam {
        std::vector<unsigned char> _defaultValue; ///< copy of the default value
        OfxBytes _bytesDefault;                   ///< what kOfxParamPropDefault points to: _defaultValue, or nothing
        bool _copyingDefault;                     ///< kOfxParamPropDefault is being pointed to _bytesDefault
        PerThreadValue<std::vector<unsigned char> > _returnValue; ///< what getV() returns, per thread (see PerThreadValue)
        // not copyable: the default property points to _bytesDefault
        BytesInstance(const BytesInstance &);
        BytesInstance &operator=(const BytesInstance &);

        /// copy the OfxBytes that kOfxParamPropDefault points to, and point the property to the copy
        OfxStatus copyDefault() OFX_EXCEPTION_SPEC;
      public:
        BytesInstance(Descriptor& descriptor, Param::SetInstance* instance = 0);

        /// the default value. kOfxParamPropDefault points to the plug-in's OfxBytes, whose data may be
        /// freed after the call that sets it (e.g. a buffer on the stack), so the instance keeps a copy,
        /// made when it is created and each time the plug-in sets the property, and the property
        /// points to the copy (as Descriptor does)
        const std::vector<unsigned char>& getDefault() const { return _defaultValue; }

        /// overridden from Instance: copies the default (see getDefault()), then calls Instance::notify(),
        /// so setDefault() sees the copy, in getDefault() and in kOfxParamPropDefault.
        /// A host subclass that overrides notify() must call BytesInstance::notify(), not
        /// Instance::notify(), or the default is not copied.
        virtual void notify(const std::string &name, bool single, int num) OFX_EXCEPTION_SPEC;

        // Deriving implementation needs to override these. In set(), the data is only valid
        // during the call: copy it.
        virtual OfxStatus get(std::vector<unsigned char> &) = 0;
        virtual OfxStatus get(OfxTime time, std::vector<unsigned char> &) = 0;
        virtual OfxStatus set(const unsigned char *data, size_t length) = 0;
        virtual OfxStatus set(OfxTime time, const unsigned char *data, size_t length) = 0;

        /// implementation of var args function
        /// Be careful: the data pointer is only valid until the next API call on this param
        virtual OfxStatus getV(va_list arg);

        /// implementation of var args function
        /// Be careful: the data pointer is only valid until the next API call on this param
        virtual OfxStatus getV(OfxTime time, va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(va_list arg);

        /// implementation of var args function
        virtual OfxStatus setV(OfxTime time, va_list arg);
      };

      class CustomInstance : public StringInstance {
      public:
        CustomInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : StringInstance(descriptor,instance) {}
      };

      class PushbuttonInstance : public Instance, public KeyframeParam {
      public:
        PushbuttonInstance(Descriptor& descriptor, Param::SetInstance* instance = 0) : Instance(descriptor,instance) {}
      };

      /// A set of parameters
      ///
      /// As we are the owning object we delete the params inside ourselves. It was tempting
      /// to make params autoref objects and have shared ownership with the client code
      /// but that adds complexity for no strong gain.
      class SetInstance : public BaseSet {
      protected:
        std::map<std::string, Instance*> _params;        ///< params by name
        std::list<Instance *>            _paramList;     ///< params list
        bool _ownsParams; // false if this instance was created from another one
      public :
        /// ctor
        ///
        /// The propery set being passed in belongs to the owning 
        /// plugin instance.
        explicit SetInstance();

        /// Copy ctor, based on another SetInstance. Parameters have just their pointers copied
        SetInstance(const SetInstance& other);

        /// dtor. 
        virtual ~SetInstance();

        /// get the params
        const std::map<std::string, Instance*> &getParams() const;

        /// get the params
        const std::list<Instance*> &getParamList() const;

        // get the param
        Instance* getParam(const std::string &name) const {
          std::map<std::string,Instance*>::const_iterator it = _params.find(name);
          if(it!=_params.end())
            return it->second;
          else
            return 0;
        }

#ifdef OFX_EXTENSIONS_NATRON
        // get the list of parameters (name) in the order they should appear in the host viewport
        virtual bool isInViewportParam(const std::string& paramName) const;
#endif

        /// The inheriting plugin instance needs to set this up to deal with
        /// plug-ins changing their own values.
        virtual void paramChangedByPlugin(Param::Instance *param) = 0;

        /// add a param
        virtual OfxStatus addParam(const std::string& name, Instance* instance);

        /// make a parameter instance
        ///
        /// Client host code needs to implement this
        virtual Instance* newParam(const std::string& name, Descriptor& Descriptor) = 0;        

        /// Triggered when the plug-in calls OfxParameterSuiteV1::paramEditBegin
        ///
        /// Client host code needs to implement this
        virtual OfxStatus editBegin(const std::string& name) = 0;

        /// Triggered when the plug-in calls OfxParameterSuiteV1::paramEditEnd
        ///
        /// Client host code needs to implement this
        virtual OfxStatus editEnd() = 0;

      };
    }
  }
}

#endif // OFXH_PARAM_H
